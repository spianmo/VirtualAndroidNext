// SPDX-License-Identifier: GPL-2.0-or-later
//
// The bridges boot test's Bluetooth LE probe (runtime/README.md, Host
// bridges: bluetooth-le), run with
//
//   am instrument -w -r [-e mode scan|gatt] [-e name <local name>] [-e scan_ms <ms>]
//       org.virtualandroidnext.bleprobe/.Probe
//
// through Android's own Bluetooth API, every wait bounded. mode scan: an
// LE scan of scan_ms (default 20000) and the counts of what it found (no
// name or address is printed): devices, connectable ones, ones with a
// name, with service UUIDs, with manufacturer data, with service data.
// mode gatt (default): a scan for the named peripheral (default "VAN
// Pulse", scan_ms default 60000), then over its GATT: connect, the MTU,
// the services (Heart Rate 0x180d and the test service), a read of Body
// Sensor Location (0x2a38: 1), a read of the test characteristic's 100-byte
// value (a long read), a write of the Heart Rate Control Point (1: ok; 2:
// the peripheral's error 0x80), a write of 300 bytes to the test
// characteristic (a prepared write) read back whole, notifications of the
// Heart Rate Measurement (at least 3 within 10 s), their end, and the
// disconnect. Each step is a status line "step=<name> ok|fail ..."; the
// result "result=ok" or "result=fail <step>: <why>".
package org.virtualandroidnext.bleprobe;

import android.app.Activity;
import android.app.Instrumentation;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanRecord;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.os.Bundle;

import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.UUID;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

public final class Probe extends Instrumentation {
    static final UUID HEART_RATE = uuid16(0x180d);
    static final UUID MEASUREMENT = uuid16(0x2a37);
    static final UUID SENSOR_LOCATION = uuid16(0x2a38);
    static final UUID CONTROL_POINT = uuid16(0x2a39);
    static final UUID CCCD = uuid16(0x2902);
    static final UUID TEST_SERVICE = UUID.fromString("7f1e0001-5642-4c45-9b3a-56414e544553");
    static final UUID TEST_VALUE = UUID.fromString("7f1e0002-5642-4c45-9b3a-56414e544553");

    static UUID uuid16(int v) {
        return UUID.fromString(String.format("0000%04x-0000-1000-8000-00805f9b34fb", v));
    }

    static final class Failure extends Exception {
        final String step;

        Failure(String step, String why) {
            super(why);
            this.step = step;
        }
    }

    // One callback of the GATT client's
    static final class Ev {
        final String kind;
        final int status;
        final int value;
        final UUID uuid;
        final byte[] bytes;

        Ev(String kind, int status, int value, UUID uuid, byte[] bytes) {
            this.kind = kind;
            this.status = status;
            this.value = value;
            this.uuid = uuid;
            this.bytes = bytes;
        }
    }

    private Bundle args;
    private final LinkedBlockingQueue<Ev> events = new LinkedBlockingQueue<>();
    private final LinkedBlockingQueue<byte[]> notifications = new LinkedBlockingQueue<>();

    @Override
    public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        args = arguments != null ? arguments : new Bundle();
        start();
    }

    @Override
    public void onStart() {
        Bundle out = new Bundle();
        try {
            if ("scan".equals(args.getString("mode", "gatt"))) {
                scanOnly();
            } else {
                gatt();
            }
            out.putString("result", "ok");
        } catch (Failure f) {
            out.putString("result", "fail " + f.step + ": " + f.getMessage());
        } catch (Throwable t) {
            out.putString("result", "fail exception: " + t);
        }
        finish(Activity.RESULT_OK, out);
    }

    private void step(String name, String what) {
        Bundle b = new Bundle();
        b.putString("step", name + " " + what);
        sendStatus(0, b);
    }

    private long arg(String key, long def) {
        String v = args.getString(key);
        return v == null ? def : Long.parseLong(v);
    }

    private BluetoothAdapter adapter() throws Failure {
        BluetoothManager m = getContext().getSystemService(BluetoothManager.class);
        BluetoothAdapter a = m == null ? null : m.getAdapter();
        if (a == null) throw new Failure("adapter", "no Bluetooth adapter");
        if (!a.isEnabled()) throw new Failure("adapter", "Bluetooth is off");
        return a;
    }

    // ---- mode scan: counts only ----

    private void scanOnly() throws Exception {
        BluetoothLeScanner scanner = adapter().getBluetoothLeScanner();
        if (scanner == null) throw new Failure("scan", "no LE scanner");
        final Map<String, ScanResult> seen = new HashMap<>();
        final int[] failed = {0};
        ScanCallback cb = new ScanCallback() {
            @Override
            public void onScanResult(int type, ScanResult r) {
                synchronized (seen) {
                    seen.put(r.getDevice().getAddress(), r);
                }
            }

            @Override
            public void onScanFailed(int code) {
                failed[0] = code;
            }
        };
        ScanSettings settings = new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build();
        scanner.startScan(null, settings, cb);
        Thread.sleep(arg("scan_ms", 20000));
        scanner.stopScan(cb);
        if (failed[0] != 0) throw new Failure("scan", "the scan failed: " + failed[0]);
        int connectable = 0, named = 0, services = 0, manufacturer = 0, serviceData = 0;
        synchronized (seen) {
            for (ScanResult r : seen.values()) {
                ScanRecord rec = r.getScanRecord();
                if (r.isConnectable()) connectable++;
                if (rec == null) continue;
                if (rec.getDeviceName() != null) named++;
                if (rec.getServiceUuids() != null && !rec.getServiceUuids().isEmpty()) services++;
                if (rec.getManufacturerSpecificData() != null && rec.getManufacturerSpecificData().size() > 0) {
                    manufacturer++;
                }
                if (rec.getServiceData() != null && !rec.getServiceData().isEmpty()) serviceData++;
            }
            step("scan", "ok devices=" + seen.size() + " connectable=" + connectable + " named=" + named
                    + " services=" + services + " manufacturer=" + manufacturer + " service_data=" + serviceData);
        }
    }

    // ---- mode gatt: the named peripheral, end to end ----

    private BluetoothDevice find(String name) throws Exception {
        BluetoothLeScanner scanner = adapter().getBluetoothLeScanner();
        if (scanner == null) throw new Failure("scan", "no LE scanner");
        final LinkedBlockingQueue<ScanResult> found = new LinkedBlockingQueue<>();
        final int[] results = {0};
        final int[] failed = {0};
        ScanCallback cb = new ScanCallback() {
            @Override
            public void onScanResult(int type, ScanResult r) {
                results[0]++;
                ScanRecord rec = r.getScanRecord();
                if (rec != null && name.equals(rec.getDeviceName())) found.offer(r);
            }

            @Override
            public void onScanFailed(int code) {
                failed[0] = code;
            }
        };
        ScanSettings settings = new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build();
        scanner.startScan(null, settings, cb);
        ScanResult r = found.poll(arg("scan_ms", 60000), TimeUnit.MILLISECONDS);
        scanner.stopScan(cb);
        if (failed[0] != 0) throw new Failure("scan", "the scan failed: " + failed[0]);
        if (r == null) throw new Failure("scan", "not found among " + results[0] + " results");
        ScanRecord rec = r.getScanRecord();
        boolean hr = rec.getServiceUuids() != null && rec.getServiceUuids().toString().contains(HEART_RATE.toString());
        step("scan", "ok connectable=" + r.isConnectable() + " heart_rate_service=" + hr + " rssi=" + r.getRssi()
                + " tx_power=" + rec.getTxPowerLevel() + " manufacturer=" + (rec.getManufacturerSpecificData(0xffff) != null)
                + " results=" + results[0]);
        if (!r.isConnectable() || !hr) throw new Failure("scan", "the advertisement lacks its service or connectability");
        return r.getDevice();
    }

    private Ev await(String step, String kind, long ms) throws Exception {
        long end = System.currentTimeMillis() + ms;
        for (;;) {
            long left = end - System.currentTimeMillis();
            Ev e = left > 0 ? events.poll(left, TimeUnit.MILLISECONDS) : null;
            if (e == null) throw new Failure(step, "no " + kind + " within " + ms + " ms");
            if (e.kind.equals("conn") && e.value == BluetoothProfile.STATE_DISCONNECTED && !kind.equals("conn")) {
                throw new Failure(step, "disconnected (status " + e.status + ")");
            }
            if (e.kind.equals(kind)) return e;
        }
    }

    private static String hex(byte[] b) {
        if (b == null) return "null";
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < Math.min(b.length, 16); i++) s.append(String.format("%02x", b[i]));
        if (b.length > 16) s.append("...(").append(b.length).append(")");
        return s.toString();
    }

    private byte[] read(BluetoothGatt g, BluetoothGattCharacteristic c, String step) throws Exception {
        if (!g.readCharacteristic(c)) throw new Failure(step, "readCharacteristic refused");
        Ev e = await(step, "read", 20000);
        if (e.status != BluetoothGatt.GATT_SUCCESS) throw new Failure(step, "status " + e.status);
        return e.bytes;
    }

    private int write(BluetoothGatt g, BluetoothGattCharacteristic c, byte[] v, String step) throws Exception {
        int rc = g.writeCharacteristic(c, v, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT);
        if (rc != BluetoothGatt.GATT_SUCCESS) throw new Failure(step, "writeCharacteristic refused: " + rc);
        return await(step, "write", 20000).status;
    }

    private void cccd(BluetoothGatt g, BluetoothGattCharacteristic c, boolean on, String step) throws Exception {
        if (!g.setCharacteristicNotification(c, on)) throw new Failure(step, "setCharacteristicNotification refused");
        BluetoothGattDescriptor d = c.getDescriptor(CCCD);
        if (d == null) throw new Failure(step, "no CCCD");
        byte[] v = on ? BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE : BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE;
        int rc = g.writeDescriptor(d, v);
        if (rc != BluetoothGatt.GATT_SUCCESS) throw new Failure(step, "writeDescriptor refused: " + rc);
        Ev e = await(step, "dwrite", 20000);
        if (e.status != BluetoothGatt.GATT_SUCCESS) throw new Failure(step, "status " + e.status);
    }

    private void gatt() throws Exception {
        BluetoothDevice device = find(args.getString("name", "VAN Pulse"));
        BluetoothGattCallback cb = new BluetoothGattCallback() {
            @Override
            public void onConnectionStateChange(BluetoothGatt g, int status, int state) {
                events.offer(new Ev("conn", status, state, null, null));
            }

            @Override
            public void onMtuChanged(BluetoothGatt g, int mtu, int status) {
                events.offer(new Ev("mtu", status, mtu, null, null));
            }

            @Override
            public void onServicesDiscovered(BluetoothGatt g, int status) {
                events.offer(new Ev("disc", status, 0, null, null));
            }

            @Override
            public void onCharacteristicRead(BluetoothGatt g, BluetoothGattCharacteristic c, byte[] v, int status) {
                events.offer(new Ev("read", status, 0, c.getUuid(), v));
            }

            @Override
            public void onCharacteristicWrite(BluetoothGatt g, BluetoothGattCharacteristic c, int status) {
                events.offer(new Ev("write", status, 0, c.getUuid(), null));
            }

            @Override
            public void onDescriptorWrite(BluetoothGatt g, BluetoothGattDescriptor d, int status) {
                events.offer(new Ev("dwrite", status, 0, d.getUuid(), null));
            }

            @Override
            public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic c, byte[] v) {
                notifications.offer(v);
            }
        };
        BluetoothGatt g = device.connectGatt(getContext(), false, cb, BluetoothDevice.TRANSPORT_LE);
        try {
            Ev e = await("connect", "conn", 40000);
            if (e.status != BluetoothGatt.GATT_SUCCESS || e.value != BluetoothProfile.STATE_CONNECTED) {
                throw new Failure("connect", "status " + e.status + " state " + e.value);
            }
            step("connect", "ok");
            if (!g.requestMtu(185)) throw new Failure("mtu", "requestMtu refused");
            e = await("mtu", "mtu", 20000);
            step("mtu", (e.status == 0 ? "ok " : "fail status " + e.status + " ") + e.value);
            if (!g.discoverServices()) throw new Failure("services", "discoverServices refused");
            e = await("services", "disc", 30000);
            if (e.status != BluetoothGatt.GATT_SUCCESS) throw new Failure("services", "status " + e.status);
            BluetoothGattService hr = g.getService(HEART_RATE);
            BluetoothGattService test = g.getService(TEST_SERVICE);
            step("services", "ok " + g.getServices().size() + " services, heart_rate=" + (hr != null) + " test=" + (test != null));
            if (hr == null || test == null) throw new Failure("services", "a service is missing");
            BluetoothGattCharacteristic location = hr.getCharacteristic(SENSOR_LOCATION);
            BluetoothGattCharacteristic control = hr.getCharacteristic(CONTROL_POINT);
            BluetoothGattCharacteristic measurement = hr.getCharacteristic(MEASUREMENT);
            BluetoothGattCharacteristic value = test.getCharacteristic(TEST_VALUE);
            if (location == null || control == null || measurement == null || value == null) {
                throw new Failure("services", "a characteristic is missing");
            }
            byte[] v = read(g, location, "read");
            if (!Arrays.equals(v, new byte[] {1})) throw new Failure("read", "body sensor location " + hex(v));
            step("read", "ok " + hex(v));
            byte[] want = new byte[100];
            for (int i = 0; i < want.length; i++) want[i] = (byte) (i * 7 + 3);
            v = read(g, value, "long-read");
            if (!Arrays.equals(v, want)) throw new Failure("long-read", "got " + hex(v));
            step("long-read", "ok " + v.length + " bytes");
            int status = write(g, control, new byte[] {1}, "write");
            if (status != BluetoothGatt.GATT_SUCCESS) throw new Failure("write", "status " + status);
            step("write", "ok");
            status = write(g, control, new byte[] {2}, "write-error");
            if (status != 0x80) throw new Failure("write-error", "status " + status + ", not 0x80");
            step("write-error", "ok 0x80");
            byte[] big = new byte[300];
            for (int i = 0; i < big.length; i++) big[i] = (byte) (i ^ 0x5a);
            status = write(g, value, big, "long-write");
            if (status != BluetoothGatt.GATT_SUCCESS) throw new Failure("long-write", "status " + status);
            v = read(g, value, "long-write");
            if (!Arrays.equals(v, big)) throw new Failure("long-write", "read back " + hex(v));
            step("long-write", "ok " + v.length + " bytes");
            notifications.clear();
            cccd(g, measurement, true, "notify");
            int n = 0;
            byte[] last = null;
            long end = System.currentTimeMillis() + 10000;
            while (n < 3 && System.currentTimeMillis() < end) {
                byte[] x = notifications.poll(Math.max(1, end - System.currentTimeMillis()), TimeUnit.MILLISECONDS);
                if (x == null) break;
                n++;
                last = x;
            }
            if (n < 3) throw new Failure("notify", n + " notifications within 10 s");
            step("notify", "ok " + n + " notifications, last " + hex(last));
            cccd(g, measurement, false, "notify-off");
            step("notify-off", "ok");
            g.disconnect();
            e = await("disconnect", "conn", 20000);
            if (e.value != BluetoothProfile.STATE_DISCONNECTED) throw new Failure("disconnect", "state " + e.value);
            step("disconnect", "ok");
        } finally {
            g.close();
        }
    }
}
