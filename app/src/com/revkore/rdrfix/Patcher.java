package com.revkore.rdrfix;

import com.android.apksig.ApkSigner;
import com.android.apksig.ApkVerifier;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.KeyFactory;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.security.spec.PKCS8EncodedKeySpec;
import java.util.*;
import java.util.zip.CRC32;
import java.util.zip.Deflater;

/**
 * Patches the game's base APK (any build: the library name and package are read from its manifest):
 *  1) in the binary AndroidManifest.xml the value of android.app.lib_name (e.g. "rdr") gets its last
 *     letter changed (e.g. "rdx"), same length, so the activity loads our library first;
 *  2) lib/arm64-v8a/lib<new name>.so (the fix) is added, stored and 16 KB aligned, with the original
 *     library name written into it;
 *  3) the APK is re-signed with the public AOSP test key.
 * Every other entry is copied byte for byte (compressed data is not touched); stored entries keep
 * the alignment Android requires (4 bytes, 16 KB for native libraries).
 */
public final class Patcher {
    public interface Log { void log(String s); }

    public static final String TESTKEY_SHA256 = "a40da80a59d170caa950cf15c18c454d47a39b26989d8b640ecd745ba71bf5dc";

    private final byte[] lib; private final PrivateKey key; private final X509Certificate cert; private final Log log;

    public Patcher(byte[] lib, byte[] pk8, byte[] pem, Log log) throws Exception {
        this.lib = lib; this.log = log;
        key = KeyFactory.getInstance("RSA").generatePrivate(new PKCS8EncodedKeySpec(pk8));
        cert = (X509Certificate) CertificateFactory.getInstance("X.509").generateCertificate(new ByteArrayInputStream(pem));
    }

    static String sha256(byte[] b) throws Exception {
        byte[] d = MessageDigest.getInstance("SHA-256").digest(b); StringBuilder s = new StringBuilder();
        for (byte x : d) s.append(String.format("%02x", x)); return s.toString();
    }

    /** True if the APK is signed with the AOSP test key only. */
    public static boolean signedWithTestKey(File apk, Log log) throws Exception {
        ApkVerifier.Result r = new ApkVerifier.Builder(apk).build().verify();
        if (!r.isVerified()) { log.log("Подпись APK не проходит проверку."); return false; }
        List<X509Certificate> c = r.getSignerCertificates();
        if (c.size() != 1) return false;
        return TESTKEY_SHA256.equals(sha256(c.get(0).getEncoded()));
    }

    /** 0 = AOSP test key, 1 = some other (modder's) key, -1 = official signature (Rockstar / Netflix / Google Play): not patched. */
    public static int signerKind(File apk, Log log) throws Exception {
        ApkVerifier.Result r = new ApkVerifier.Builder(apk).build().verify();
        List<X509Certificate> c = r.isVerified() ? r.getSignerCertificates() : Collections.<X509Certificate>emptyList();
        if (c.isEmpty()) { log.log("Подпись APK не проверяется: файл повреждён или не подписан."); return 1; }
        String dn = c.get(0).getSubjectX500Principal().getName();
        log.log("Подпись: " + dn);
        if (c.size() == 1 && TESTKEY_SHA256.equals(sha256(c.get(0).getEncoded()))) return 0;
        String u = dn.toLowerCase(Locale.ROOT);
        if (u.contains("rockstar") || u.contains("take-two") || u.contains("take two") || u.contains("netflix") || u.contains("o=google")) return -1;
        return 1;
    }

    // ---------------- zip model ----------------
    static final class Entry { String name; int flags, method, time, date; long crc, csize, usize, off; byte[] newData; boolean isNew, store; }

    static int u16(ByteBuffer b, int p) { return b.getShort(p) & 0xffff; }
    static long u32(ByteBuffer b, int p) { return b.getInt(p) & 0xffffffffL; }

    static List<Entry> readCentral(RandomAccessFile f) throws IOException {
        long len = f.length(); int tail = (int) Math.min(len, 65557);
        byte[] t = new byte[tail]; f.seek(len - tail); f.readFully(t);
        ByteBuffer b = ByteBuffer.wrap(t).order(ByteOrder.LITTLE_ENDIAN);
        int eocd = -1; for (int i = tail - 22; i >= 0; i--) if (b.getInt(i) == 0x06054b50) { eocd = i; break; }
        if (eocd < 0) throw new IOException("не ZIP-файл");
        int n = u16(b, eocd + 10); long cdSize = u32(b, eocd + 12), cdOff = u32(b, eocd + 16);
        if (cdOff == 0xffffffffL) throw new IOException("ZIP64 не поддерживается");
        byte[] cd = new byte[(int) cdSize]; f.seek(cdOff); f.readFully(cd);
        ByteBuffer c = ByteBuffer.wrap(cd).order(ByteOrder.LITTLE_ENDIAN);
        List<Entry> out = new ArrayList<>(); int p = 0;
        for (int i = 0; i < n; i++) {
            if (c.getInt(p) != 0x02014b50) throw new IOException("битый каталог ZIP");
            Entry e = new Entry();
            e.flags = u16(c, p + 8); e.method = u16(c, p + 10); e.time = u16(c, p + 12); e.date = u16(c, p + 14);
            e.crc = u32(c, p + 16); e.csize = u32(c, p + 20); e.usize = u32(c, p + 24);
            int nl = u16(c, p + 28), xl = u16(c, p + 30), cl = u16(c, p + 32); e.off = u32(c, p + 42);
            e.name = new String(cd, p + 46, nl, StandardCharsets.UTF_8);
            out.add(e); p += 46 + nl + xl + cl;
        }
        return out;
    }

    static byte[] readEntry(RandomAccessFile f, Entry e) throws IOException {
        byte[] lh = new byte[30]; f.seek(e.off); f.readFully(lh);
        ByteBuffer b = ByteBuffer.wrap(lh).order(ByteOrder.LITTLE_ENDIAN);
        long data = e.off + 30 + u16(b, 26) + u16(b, 28);
        byte[] raw = new byte[(int) e.csize]; f.seek(data); f.readFully(raw);
        if (e.method == 0) return raw;
        java.util.zip.Inflater inf = new java.util.zip.Inflater(true); inf.setInput(raw);
        byte[] o = new byte[(int) e.usize];
        try { int k = 0; while (k < o.length) { int r = inf.inflate(o, k, o.length - k); if (r == 0 && (inf.finished() || inf.needsInput())) break; k += r; } }
        catch (java.util.zip.DataFormatException x) { throw new IOException(x); } finally { inf.end(); }
        return o;
    }

    static byte[] deflate(byte[] in) {
        Deflater d = new Deflater(Deflater.BEST_COMPRESSION, true); d.setInput(in); d.finish();
        ByteArrayOutputStream o = new ByteArrayOutputStream(); byte[] buf = new byte[65536];
        while (!d.finished()) o.write(buf, 0, d.deflate(buf)); d.end(); return o.toByteArray();
    }

    // ---------------- binary manifest ----------------
    /** What the manifest says about the game. */
    public static final class ManifestInfo { public String pkg, libName, version; int libStr = -1; }

    static final int ATTR_NAME = 0x01010003, ATTR_VALUE = 0x01010024, ATTR_VERSION_NAME = 0x0101021c;

    /** Reads the package name and the android.app.lib_name value (string-pool index) from a binary manifest. */
    public static ManifestInfo readManifest(byte[] m) {
        ByteBuffer b = ByteBuffer.wrap(m).order(ByteOrder.LITTLE_ENDIAN);
        ManifestInfo info = new ManifestInfo();
        if (m.length < 8 || u16(b, 0) != 3) return info;
        String[] pool = null; int[] resIds = new int[0];
        int p = u16(b, 2);
        while (p + 8 <= m.length) {
            int type = u16(b, p), hs = u16(b, p + 2), size = b.getInt(p + 4);
            if (size <= 0) break;
            if (type == 1) pool = readPool(m, p);
            else if (type == 0x180) { resIds = new int[(size - hs) / 4]; for (int i = 0; i < resIds.length; i++) resIds[i] = b.getInt(p + hs + 4 * i); }
            else if (type == 0x102 && pool != null) {
                String tag = str(pool, b.getInt(p + 20));
                int as = u16(b, p + 24), asz = u16(b, p + 26), ac = u16(b, p + 28);
                int nameStr = -1, valueStr = -1; String pkg = null, ver = null;
                for (int i = 0; i < ac; i++) {
                    int a = p + 16 + as + i * asz;
                    int an = b.getInt(a + 4), raw = b.getInt(a + 8); int dt = m[a + 15] & 0xff, data = b.getInt(a + 16);
                    int id = an >= 0 && an < resIds.length ? resIds[an] : 0; String aname = str(pool, an);
                    int sidx = raw >= 0 ? raw : (dt == 3 ? data : -1);
                    if (id == ATTR_NAME || (id == 0 && "name".equals(aname))) nameStr = sidx;
                    if (id == ATTR_VALUE || (id == 0 && "value".equals(aname))) valueStr = sidx;
                    if ("package".equals(aname) && id == 0) pkg = str(pool, sidx);
                    if (id == ATTR_VERSION_NAME || (id == 0 && "versionName".equals(aname))) ver = str(pool, sidx);
                }
                if ("manifest".equals(tag) && pkg != null) info.pkg = pkg;
                if ("manifest".equals(tag) && ver != null) info.version = ver;
                if ("meta-data".equals(tag) && "android.app.lib_name".equals(str(pool, nameStr)) && valueStr >= 0) { info.libStr = valueStr; info.libName = str(pool, valueStr); }
            }
            p += size;
        }
        return info;
    }

    static String str(String[] pool, int i) { return pool != null && i >= 0 && i < pool.length ? pool[i] : null; }

    /** Offsets of the characters of string i in the pool chunk at p: {charStart, length, utf8?1:0}. */
    static int[] poolPos(byte[] m, int p, int i) {
        ByteBuffer b = ByteBuffer.wrap(m).order(ByteOrder.LITTLE_ENDIAN);
        int hs = u16(b, p + 2), flags = b.getInt(p + 16), sstart = b.getInt(p + 20);
        boolean utf8 = (flags & 0x100) != 0;
        int q = p + sstart + b.getInt(p + hs + 4 * i);
        if (utf8) {
            int n = m[q] & 0xff; q += (n & 0x80) != 0 ? 2 : 1;
            int n2 = m[q] & 0xff; if ((n2 & 0x80) != 0) { n2 = ((n2 & 0x7f) << 8) | (m[q + 1] & 0xff); q += 2; } else q += 1;
            return new int[]{q, n2, 1};
        }
        int n = u16(b, q); q += 2; if ((n & 0x8000) != 0) { n = ((n & 0x7fff) << 16) | u16(b, q); q += 2; }
        return new int[]{q, n, 0};
    }

    static String[] readPool(byte[] m, int p) {
        ByteBuffer b = ByteBuffer.wrap(m).order(ByteOrder.LITTLE_ENDIAN);
        int cnt = b.getInt(p + 8); String[] out = new String[cnt];
        for (int i = 0; i < cnt; i++) {
            int[] s = poolPos(m, p, i);
            out[i] = s[2] == 1 ? new String(m, s[0], s[1], StandardCharsets.UTF_8) : new String(m, s[0], s[1] * 2, StandardCharsets.UTF_16LE);
        }
        return out;
    }

    /** Rewrites string idx of the manifest's string pool to newName (same length, ASCII). */
    static void setPoolString(byte[] m, int idx, String newName) {
        ByteBuffer b = ByteBuffer.wrap(m).order(ByteOrder.LITTLE_ENDIAN);
        int p = u16(b, 2);
        while (p + 8 <= m.length && u16(b, p) != 1) p += b.getInt(p + 4);
        int[] s = poolPos(m, p, idx);
        if (s[1] != newName.length()) throw new IllegalArgumentException("length");
        for (int k = 0; k < s[1]; k++) { if (s[2] == 1) m[s[0] + k] = (byte) newName.charAt(k); else { m[s[0] + 2 * k] = (byte) newName.charAt(k); m[s[0] + 2 * k + 1] = 0; } }
    }

    /** Our library name for a given game library name: same length, last letter changed. */
    public static String fixName(String orig) {
        char last = orig.charAt(orig.length() - 1);
        return orig.substring(0, orig.length() - 1) + (last == 'x' ? 'q' : 'x');
    }

    static final byte[] MARK = "RDXORIG=".getBytes(StandardCharsets.US_ASCII);
    static int indexOf(byte[] h, byte[] n) { outer: for (int i = 0; i + n.length <= h.length; i++) { for (int j = 0; j < n.length; j++) if (h[i + j] != n[j]) continue outer; return i; } return -1; }
    /** If lib is one of ours, the original library name written into it, else null. */
    static String markedOrig(byte[] lib) {
        int i = indexOf(lib, MARK); if (i < 0) return null; int s = i + MARK.length, e = s; while (e < lib.length && lib[e] != 0) e++;
        return new String(lib, s, e - s, StandardCharsets.US_ASCII);
    }
    byte[] libFor(String orig) {
        byte[] l = lib.clone(); int i = indexOf(l, MARK);
        if (i < 0 || orig.length() > 55) throw new IllegalStateException("bad fix library");
        int s = i + MARK.length; Arrays.fill(l, s, s + 56, (byte) 0);
        byte[] o = orig.getBytes(StandardCharsets.US_ASCII); System.arraycopy(o, 0, l, s, o.length); return l;
    }

    static boolean isSig(String n) {
        String u = n.toUpperCase(Locale.ROOT);
        return u.equals("META-INF/MANIFEST.MF") || (u.startsWith("META-INF/") && u.indexOf('/', 9) < 0
                && (u.endsWith(".SF") || u.endsWith(".RSA") || u.endsWith(".DSA") || u.endsWith(".EC")));
    }

    // ---------------- main step ----------------
    /** Patches base; returns the game's manifest info (package name, original library name). */
    public ManifestInfo patch(File base, File work, File out) throws Exception { return patch(base, work, out, false); }

    /** deleteBase: remove base as soon as it has been copied into work (saves disk space on the phone). */
    public ManifestInfo patch(File base, File work, File out, boolean deleteBase) throws Exception {
        ManifestInfo mi;
        try (RandomAccessFile f = new RandomAccessFile(base, "r")) {
            List<Entry> es = readCentral(f); Map<String, Entry> byName = new HashMap<>();
            for (Entry e : es) byName.put(e.name, e);
            Entry man = byName.get("AndroidManifest.xml");
            if (man == null) throw new IOException("в APK нет AndroidManifest.xml");
            if (man.usize > (16 << 20) || man.csize > (16 << 20)) throw new IOException("AndroidManifest.xml слишком большой: это не сборка RDR");
            byte[] m = readEntry(f, man);
            mi = readManifest(m);
            if (mi.libName == null || mi.libName.isEmpty() || !mi.libName.matches("[A-Za-z0-9_]+"))
                throw new IOException("в манифесте нет android.app.lib_name: это не сборка RDR с NativeActivity");
            String orig = mi.libName, cur = mi.libName;
            Entry mine = byName.get("lib/arm64-v8a/lib" + cur + ".so");
            // only our own small library can carry the marker; the game's library is over 1 GB and must not be read into memory
            String marked = mine != null && mine.usize > 0 && mine.usize < (8 << 20) && mine.csize < (8 << 20) ? markedOrig(readEntry(f, mine)) : null;
            if (marked != null) { orig = marked; log.log("Сборка уже исправлена раньше, обновляю исправление."); }
            else { cur = fixName(orig); setPoolString(m, mi.libStr, cur); log.log("Библиотека игры: lib" + orig + ".so, исправление: lib" + cur + ".so"); }
            mi.libName = orig;
            log.log("Пакет: " + mi.pkg + ", версия игры: " + mi.version);
            String libPath = "lib/arm64-v8a/lib" + cur + ".so";
            List<Entry> keep = new ArrayList<>();
            for (Entry e : es) { if (isSig(e.name) || e.name.equals(libPath)) continue; keep.add(e); }
            man.newData = m;
            Entry l = new Entry(); l.name = libPath; l.newData = libFor(orig); l.isNew = true; l.store = true; l.time = 0; l.date = (2026 - 1980) << 9 | 12 << 5 | 31;
            keep.add(l);
            writeZip(f, keep, work);
        }
        if (deleteBase) base.delete();
        log.log("Подписываю тестовым ключом Android…");
        ApkSigner.SignerConfig sc = new ApkSigner.SignerConfig.Builder("CERT", key, Collections.singletonList(cert)).build();
        new ApkSigner.Builder(Collections.singletonList(sc)).setInputApk(work).setOutputApk(out)
                .setCreatedBy("RDR Mali Fix").setAlignmentPreserved(true).build().sign();
        work.delete();
        return mi;
    }

    /** Reads the manifest of an APK without patching it. */
    public static ManifestInfo inspect(File apk) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(apk, "r")) {
            for (Entry e : readCentral(f)) if (e.name.equals("AndroidManifest.xml")) return readManifest(readEntry(f, e));
        }
        return new ManifestInfo();
    }

    static void writeZip(RandomAccessFile f, List<Entry> es, File out) throws IOException {
        try (OutputStream os = new BufferedOutputStream(new FileOutputStream(out), 1 << 20)) {
            CountingOut o = new CountingOut(os); ByteArrayOutputStream cd = new ByteArrayOutputStream();
            byte[] buf = new byte[1 << 20];
            for (Entry e : es) {
                byte[] name = e.name.getBytes(StandardCharsets.UTF_8);
                byte[] data = null; long srcData = 0;
                if (e.newData != null) {
                    CRC32 crc = new CRC32(); crc.update(e.newData); e.crc = crc.getValue(); e.usize = e.newData.length;
                    if (e.store) { data = e.newData; e.method = 0; } else { data = deflate(e.newData); e.method = 8; }
                    e.csize = data.length; e.flags = 0;
                } else {
                    byte[] lh = new byte[30]; f.seek(e.off); f.readFully(lh);
                    ByteBuffer b = ByteBuffer.wrap(lh).order(ByteOrder.LITTLE_ENDIAN);
                    srcData = e.off + 30 + u16(b, 26) + u16(b, 28);
                    e.flags &= ~0x0008; // sizes go into the local header, no data descriptor
                }
                long lho = o.n;
                int pad = 0;
                if (e.method == 0) { // Android needs stored entries aligned: 16 KB for native libraries, 4 bytes otherwise
                    int al = e.name.endsWith(".so") ? 16384 : 4;
                    long dataAt = lho + 30 + name.length;
                    pad = (int) ((al - dataAt % al) % al);
                }
                ByteBuffer h = ByteBuffer.allocate(30).order(ByteOrder.LITTLE_ENDIAN);
                h.putInt(0x04034b50).putShort((short) 20).putShort((short) e.flags).putShort((short) e.method)
                 .putShort((short) e.time).putShort((short) e.date).putInt((int) e.crc).putInt((int) e.csize).putInt((int) e.usize)
                 .putShort((short) name.length).putShort((short) pad);
                o.write(h.array()); o.write(name); if (pad > 0) o.write(new byte[pad]);
                if (data != null) o.write(data);
                else { f.seek(srcData); long left = e.csize; while (left > 0) { int k = (int) Math.min(buf.length, left); f.readFully(buf, 0, k); o.write(buf, 0, k); left -= k; } }
                ByteBuffer c = ByteBuffer.allocate(46).order(ByteOrder.LITTLE_ENDIAN);
                c.putInt(0x02014b50).putShort((short) 20).putShort((short) 20).putShort((short) e.flags).putShort((short) e.method)
                 .putShort((short) e.time).putShort((short) e.date).putInt((int) e.crc).putInt((int) e.csize).putInt((int) e.usize)
                 .putShort((short) name.length).putShort((short) 0).putShort((short) 0).putShort((short) 0).putShort((short) 0)
                 .putInt(0).putInt((int) lho);
                cd.write(c.array()); cd.write(name);
            }
            long cdOff = o.n; byte[] cdb = cd.toByteArray(); o.write(cdb);
            ByteBuffer z = ByteBuffer.allocate(22).order(ByteOrder.LITTLE_ENDIAN);
            z.putInt(0x06054b50).putShort((short) 0).putShort((short) 0).putShort((short) es.size()).putShort((short) es.size())
             .putInt(cdb.length).putInt((int) cdOff).putShort((short) 0);
            o.write(z.array());
        }
    }

    static final class CountingOut extends FilterOutputStream {
        long n; CountingOut(OutputStream o) { super(o); }
        @Override public void write(int b) throws IOException { out.write(b); n++; }
        @Override public void write(byte[] b, int off, int len) throws IOException { out.write(b, off, len); n += len; }
    }
}
