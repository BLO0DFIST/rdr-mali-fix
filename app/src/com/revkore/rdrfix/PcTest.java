package com.revkore.rdrfix;
import java.io.File; import java.nio.file.Files;
public class PcTest { public static void main(String[] a) throws Exception {
    Patcher p = new Patcher(Files.readAllBytes(new File(a[1]).toPath()), Files.readAllBytes(new File(a[2]).toPath()), Files.readAllBytes(new File(a[3]).toPath()), System.out::println);
    System.out.println("signer kind: " + Patcher.signerKind(new File(a[0]), System.out::println));
    long t = System.currentTimeMillis(); Patcher.ManifestInfo mi = p.patch(new File(a[0]), new File(a[4] + ".work"), new File(a[4]));
    System.out.println("done ms=" + (System.currentTimeMillis() - t) + " pkg=" + mi.pkg + " orig=" + mi.libName + " testkey(out)=" + Patcher.signedWithTestKey(new File(a[4]), System.out::println));
    Patcher.ManifestInfo o = Patcher.inspect(new File(a[4])); System.out.println("out manifest lib_name=" + o.libName + " pkg=" + o.pkg); } }
