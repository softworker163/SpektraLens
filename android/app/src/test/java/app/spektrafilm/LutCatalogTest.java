// SPDX-License-Identifier: GPL-3.0-or-later
package app.spektrafilm;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

public final class LutCatalogTest {
  public static void main(String[] args) throws Exception {
    String cube2 =
        "TITLE \"My Custom Film\"\n"
            + "LUT_3D_SIZE 2\n"
            + "DOMAIN_MIN 0.0 0.0 0.0\n"
            + "DOMAIN_MAX 1.0 1.0 1.0\n"
            + "0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
            + "0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
    LutCatalog.CubeValidation val =
        LutCatalog.parseAndValidateCube(
            new ByteArrayInputStream(cube2.getBytes(StandardCharsets.UTF_8)), "fallback.cube");
    if (val.size3d != 2 || !"My Custom Film".equals(val.title)) {
      throw new AssertionError("Unexpected parsed title/size: " + val.title + " / " + val.size3d);
    }

    boolean rejected = false;
    try {
      LutCatalog.parseAndValidateCube(
          new ByteArrayInputStream("LUT_3D_SIZE 2\n0 0 0\n".getBytes(StandardCharsets.UTF_8)),
          "bad.cube");
    } catch (IOException expected) {
      rejected = true;
    }
    if (!rejected) throw new AssertionError("Truncated cube should fail validation");

    File tmpDir = Files.createTempDirectory("lut-catalog-test").toFile();
    try {
      LutCatalog.LutEntry imported =
          LutCatalog.importCube(
              new ByteArrayInputStream(cube2.getBytes(StandardCharsets.UTF_8)),
              "test_film.cube",
              tmpDir);
      List<LutCatalog.LutEntry> entries = LutCatalog.listAll(null, tmpDir);
      if (entries.size() != 1 || !entries.get(0).id.equals(imported.id)) {
        throw new AssertionError("Imported entry missing from catalog");
      }
      if (LutCatalog.resolvePath(imported.id, null, tmpDir).isEmpty()) {
        throw new AssertionError("Resolved path should not be empty");
      }
      LutCatalog.renameUserLut(imported.id, "Renamed Film", tmpDir);
      entries = LutCatalog.listAll(null, tmpDir);
      if (!"Renamed Film".equals(entries.get(0).name)) {
        throw new AssertionError("Rename failed: " + entries.get(0).name);
      }
      LutCatalog.deleteUserLut(imported.id, tmpDir);
      if (!LutCatalog.listAll(null, tmpDir).isEmpty()) {
        throw new AssertionError("Delete failed");
      }
    } finally {
      for (File f : tmpDir.listFiles()) f.delete();
      tmpDir.delete();
    }
    System.out.println("LutCatalogTest PASSED");
  }
}
