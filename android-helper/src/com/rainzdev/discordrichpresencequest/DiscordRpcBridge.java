package com.rainzdev.discordrichpresencequest;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Parcel;
import android.os.RemoteException;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

public final class DiscordRpcBridge {
    private static final String TAG = "DRPQuestBridge";
    private static final String SERVICE_DESCRIPTOR = "com.discord.socialsdk.rpc.IDiscordRpcService";
    private static final String CONNECTION_DESCRIPTOR = "com.discord.socialsdk.rpc.IDiscordRpcConnection";
    private static final String CALLBACK_DESCRIPTOR = "com.discord.socialsdk.rpc.IDiscordRpcCallback";
    private static final String SERVICE_ACTION = "com.discord.socialsdk.rpc.IDiscordRpcService";

    private final Context context;
    private final android.os.Handler handler = new android.os.Handler(android.os.Looper.getMainLooper());
    private static final long TIMEOUT_MS = 10000;
    private volatile String state = "DISCONNECTED";
    private volatile String lastError = "";
    private Binding active;
    private IBinder connection;
    private String pendingFrame;
    // Serialize outgoing calls without blocking Binder callbacks on the state lock.
    private final Object sendLock = new Object();

    private final class Binding extends Binder implements ServiceConnection {
        final long applicationId;
        final String version;
        final Runnable timeout = () -> {
            synchronized (DiscordRpcBridge.this) {
                if (connection == null) terminate(this, "Discord RPC binding timed out");
            }
        };

        Binding(long applicationId, String version) {
            this.applicationId = applicationId;
            this.version = version;
            attachInterface((IInterface) null, CALLBACK_DESCRIPTOR);
        }

        @Override
        public boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
            if (code == INTERFACE_TRANSACTION) {
                if (reply != null) reply.writeString(CALLBACK_DESCRIPTOR);
                return true;
            }
            if (code != 1 && code != 2) return super.onTransact(code, data, reply, flags);
            data.enforceInterface(CALLBACK_DESCRIPTOR);
            synchronized (DiscordRpcBridge.this) {
                if (active == this) {
                    if (code == 1) handleIncomingFrame(data.readString());
                    else terminate(this, "Discord closed: " + data.readInt() + ": " + data.readString());
                }
            }
            if (reply != null) reply.writeNoException();
            return true;
        }

        @Override
        public void onServiceConnected(ComponentName name, IBinder service) {
            synchronized (DiscordRpcBridge.this) {
                if (active != this) return;
            }
            // A slow synchronous handshake must not block the main looper's timeout.
            new Thread(() -> handshake(service), "Discord RPC connect").start();
        }

        private void handshake(IBinder service) {
            Parcel data = Parcel.obtain();
            Parcel reply = Parcel.obtain();
            try {
                data.writeInterfaceToken(SERVICE_DESCRIPTOR);
                data.writeLong(applicationId);
                data.writeString(version);
                data.writeStrongBinder(this);
                if (!service.transact(1, data, reply, 0)) throw new RemoteException("Connect rejected");
                reply.readException();
                IBinder connected = reply.readStrongBinder();
                if (connected == null) throw new RemoteException("Discord refused the RPC connection");
                synchronized (sendLock) {
                    String queued;
                    synchronized (DiscordRpcBridge.this) {
                        if (active != this) return;
                        handler.removeCallbacks(timeout);
                        connection = connected;
                        if (!"READY".equals(state)) state = "CONNECTED";
                        queued = pendingFrame;
                        pendingFrame = null;
                    }
                    if (queued != null) transmit(this, connected, queued);
                }
            } catch (RemoteException | RuntimeException error) {
                terminate(this, "Connect failed: " + error);
            } finally {
                reply.recycle();
                data.recycle();
            }
        }

        @Override public void onServiceDisconnected(ComponentName name) {
            terminate(this, "Discord RPC service disconnected");
        }
        @Override public void onBindingDied(ComponentName name) {
            terminate(this, "Discord RPC binding died");
        }
        @Override public void onNullBinding(ComponentName name) {
            terminate(this, "Discord returned a null RPC binding");
        }
    }

    public DiscordRpcBridge(Context context) {
        // Some test or vendor contexts return null here. Retain the validated
        // Activity context rather than storing a null reference for bindService.
        Context applicationContext = context.getApplicationContext();
        this.context = applicationContext != null ? applicationContext : context;
    }

    public synchronized boolean connect(long applicationId, String version) {
        if (active != null) return true;
        lastError = "";
        state = "BINDING";
        Binding binding = new Binding(applicationId, version);
        active = binding;
        Intent intent = new Intent(SERVICE_ACTION);
        intent.setComponent(new ComponentName("com.discord", "com.discord.socialrpc.DiscordRpcService"));
        try {
            if (context.bindService(intent, binding, Context.BIND_AUTO_CREATE)) {
                handler.postDelayed(binding.timeout, TIMEOUT_MS);
                return true;
            }
            terminate(binding, "Discord RPC service was not found. Install Discord and apply the Beat Saber package-visibility patch.");
        } catch (RuntimeException error) {
            terminate(binding, "Could not bind Discord RPC service: " + error);
        }
        return false;
    }

    public boolean sendFrame(String frame) {
        synchronized (sendLock) {
            Binding binding;
            IBinder target;
            synchronized (this) {
                binding = active;
                if (binding == null) return false;
                target = connection;
                if (target == null) {
                    pendingFrame = frame;
                    return true;
                }
            }
            return transmit(binding, target, frame);
        }
    }

    private boolean transmit(Binding binding, IBinder target, String frame) {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(CONNECTION_DESCRIPTOR);
            data.writeString(frame);
            if (!target.transact(1, data, reply, 0)) throw new RemoteException("Discord rejected the frame");
            reply.readException();
            return true;
        } catch (RemoteException | RuntimeException error) {
            // Drop the dead connection so the next native send can reconnect
            // instead of repeatedly transacting on the same failed binder.
            terminate(binding, "Send failed: " + error);
            return false;
        } finally {
            reply.recycle();
            data.recycle();
        }
    }

    private synchronized void terminate(Binding binding, String error) {
        if (active != binding) return;
        active = null;
        handler.removeCallbacks(binding.timeout);
        connection = null;
        pendingFrame = null;
        try {
            context.unbindService(binding);
        } catch (IllegalArgumentException ignored) {
            // bindService may have failed before Android registered the binding.
        }
        if (error != null) fail(error);
        else state = "DISCONNECTED";
    }

    public void disconnect() {
        IBinder target;
        synchronized (this) {
            if (active == null) return;
            target = connection;
            terminate(active, null);
        }
        if (target == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(CONNECTION_DESCRIPTOR);
            target.transact(2, data, reply, 0);
            reply.readException();
        } catch (RemoteException | RuntimeException error) {
            Log.w(TAG, "Disconnect transaction failed", error);
        } finally {
            reply.recycle();
            data.recycle();
        }
    }

    public String getState() {
        return state;
    }

    public String getLastError() {
        return lastError;
    }

    private void handleIncomingFrame(String frame) {
        if (frame == null) {
            lastError = "Discord sent a null RPC callback frame";
            Log.w(TAG, lastError);
            return;
        }

        try {
            // Parsing the JSON is resilient to whitespace and field ordering,
            // unlike the previous raw substring check for the READY event.
            JSONObject message = new JSONObject(frame);
            String event = message.optString("evt", "");
            if ("READY".equals(event)) {
                state = "READY";
                Log.d(TAG, "Discord RPC is ready");
                return;
            }
            if ("ERROR".equals(event)) {
                JSONObject details = message.optJSONObject("data");
                String code = details == null ? "" : details.optString("code", "");
                String text = details == null ? "" : details.optString("message", "");
                lastError = "Discord ERROR" + (code.isEmpty() ? "" : " " + code) +
                    (text.isEmpty() ? ": " + frame : ": " + text);
                // Do not mark the Binder connection itself as failed: Discord can
                // reject one activity while the service remains healthy. Native
                // code polls this diagnostic on the next presence update.
                Log.w(TAG, lastError);
                return;
            }
            if ("SET_ACTIVITY".equals(message.optString("cmd"))) lastError = "";
        } catch (JSONException error) {
            lastError = "Could not parse Discord callback frame: " + error + "; frame=" + frame;
            Log.w(TAG, lastError);
        }
    }

    private void fail(String message) {
        lastError = message;
        state = "ERROR";
        Log.e(TAG, message);
    }
}
