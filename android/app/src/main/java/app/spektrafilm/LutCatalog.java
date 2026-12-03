// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
package app.spektrafilm;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.*;

/** Manages built-in and user-imported .cube 3D/1D LUTs without Android framework dependencies. */
final class LutCatalog {
  static final long MAX_CUBE_BYTES = 16L * 1024L * 1024L;
  static final String[] CATEGORIES = {"全部", "自导入", "三星", "富士", "人像", "日系", "电影", "夜景", "黑白"};

  static final class LutEntry {
    final String id;
    final String name;
    final String subtitle;
    final String category;
    final String file;
    final int size;
    final boolean userImported;
    final boolean monochrome;

    LutEntry(
        String id,
        String name,
        String subtitle,
        String category,
        String file,
        int size,
        boolean userImported,
        boolean monochrome) {
      this.id = id;
      this.name = name;
      this.subtitle = subtitle;
      this.category = category;
      this.file = file;
      this.size = size;
      this.userImported = userImported;
      this.monochrome = monochrome;
    }
  }

  static final class CubeValidation {
    final int size3d;
    final int size1d;
    final String title;
    final byte[] bytes;

    CubeValidation(int size3d, int size1d, String title, byte[] bytes) {
      this.size3d = size3d;
      this.size1d = size1d;
      this.title = title;
      this.bytes = bytes;
    }
  }

  private LutCatalog() {}

  static String readUtf8(InputStream input) throws IOException {
    ByteArrayOutputStream rawOut = new ByteArrayOutputStream();
    byte[] buf = new byte[16384];
    int read;
    while ((read = input.read(buf)) != -1) {
      rawOut.write(buf, 0, read);
    }
    return new String(rawOut.toByteArray(), StandardCharsets.UTF_8);
  }

  static CubeValidation parseAndValidateCube(InputStream input, String fallbackTitle)
      throws IOException {
    ByteArrayOutputStream rawOut = new ByteArrayOutputStream();
    byte[] buf = new byte[16384];
    long total = 0;
    int read;
    while ((read = input.read(buf)) != -1) {
      total += read;
      if (total > MAX_CUBE_BYTES) {
        throw new IOException("LUT 文件过大（最大支持 16 MB）");
      }
      rawOut.write(buf, 0, read);
    }
    byte[] bytes = rawOut.toByteArray();
    if (bytes.length == 0) throw new IOException("LUT 文件为空");

    String text = new String(bytes, StandardCharsets.UTF_8);
    int size3d = 0;
    int size1d = 0;
    int dataRows = 0;
    String title = "";
    try (BufferedReader reader = new BufferedReader(new StringReader(text))) {
      String line;
      while ((line = reader.readLine()) != null) {
        String s = line.trim();
        if (s.isEmpty() || s.startsWith("#")) continue;
        if (s.startsWith("TITLE")) {
          String rest = s.substring(5).trim();
          if (rest.startsWith("\"") && rest.endsWith("\"") && rest.length() >= 2) {
            rest = rest.substring(1, rest.length() - 1).trim();
          }
          if (!rest.isEmpty()) title = rest;
          continue;
        }
        if (s.startsWith("LUT_3D_SIZE")) {
          size3d = parsePositiveInt(s.substring(11).trim(), "LUT_3D_SIZE");
          if (size3d < 2 || size3d > 128) throw new IOException("3D LUT 尺寸不支持：" + size3d);
          continue;
        }
        if (s.startsWith("LUT_1D_SIZE")) {
          size1d = parsePositiveInt(s.substring(11).trim(), "LUT_1D_SIZE");
          if (size1d < 2 || size1d > 65536) throw new IOException("1D LUT 尺寸不支持：" + size1d);
          continue;
        }
        if (s.startsWith("DOMAIN_MIN")
            || s.startsWith("DOMAIN_MAX")
            || s.startsWith("LUT_3D_INPUT_RANGE")
            || s.startsWith("LUT_1D_INPUT_RANGE")) {
          continue;
        }
        char first = s.charAt(0);
        if ((first >= '0' && first <= '9') || first == '-' || first == '+' || first == '.') {
          String[] parts = s.split("\\s+");
          if (parts.length < 3) throw new IOException("LUT 数据行格式不正确");
          for (int i = 0; i < 3; i++) {
            float v = Float.parseFloat(parts[i]);
            if (!Float.isFinite(v)) throw new IOException("LUT 包含无效数值");
          }
          dataRows++;
        }
      }
    } catch (NumberFormatException ex) {
      throw new IOException("LUT 数值解析失败：" + ex.getMessage(), ex);
    }

    if (size3d >= 2) {
      long expected = (long) size3d * size3d * size3d;
      if (dataRows != expected) {
        throw new IOException("3D LUT 点数不匹配（期望 " + expected + "，实际 " + dataRows + "）");
      }
    } else if (size1d >= 2) {
      if (dataRows != size1d) {
        throw new IOException("1D LUT 点数不匹配（期望 " + size1d + "，实际 " + dataRows + "）");
      }
    } else {
      throw new IOException("未找到有效 LUT_3D_SIZE 或 LUT_1D_SIZE 声明");
    }

    String cleanName = cleanDisplayName(!title.isEmpty() ? title : fallbackTitle);
    return new CubeValidation(size3d, size1d, cleanName, bytes);
  }

  private static int parsePositiveInt(String s, String label) throws IOException {
    try {
      String first = s.split("\\s+")[0];
      return Integer.parseInt(first);
    } catch (Exception ex) {
      throw new IOException(label + " 参数无效", ex);
    }
  }

  static String cleanDisplayName(String raw) {
    if (raw == null) return "自定义 LUT";
    String s = raw.trim();
    if (s.toLowerCase(Locale.ROOT).endsWith(".cube")) {
      s = s.substring(0, s.length() - 5).trim();
    }
    s = s.replace('_', ' ').replaceAll("\\s+", " ").trim();
    if (s.isEmpty()) return "自定义 LUT";
    return s.length() > 28 ? s.substring(0, 28) : s;
  }

  static List<LutEntry> listAll(File builtinLutDir, File userLutDir) {
    List<LutEntry> all = new ArrayList<>();
    if (userLutDir != null) {
      all.addAll(readCatalogFile(new File(userLutDir, "catalog.json"), true));
    }
    if (builtinLutDir != null) {
      all.addAll(readCatalogFile(new File(builtinLutDir, "catalog.json"), false));
    }
    return all;
  }

  static LutEntry findById(List<LutEntry> list, String id) {
    if (id == null || id.isEmpty() || "none".equals(id)) return null;
    for (LutEntry e : list) if (e.id.equals(id)) return e;
    return null;
  }

  static String resolvePath(String id, File builtinLutDir, File userLutDir) {
    if (id == null || id.isEmpty() || "none".equals(id)) return "";
    if (userLutDir != null) {
      File uf = new File(userLutDir, id + ".cube");
      if (uf.isFile() && uf.length() > 0) return uf.getAbsolutePath();
    }
    if (builtinLutDir != null) {
      File bf = new File(builtinLutDir, id + ".cube");
      if (bf.isFile() && bf.length() > 0) return bf.getAbsolutePath();
    }
    return "";
  }

  static LutEntry importCube(InputStream input, String fileName, File userLutDir)
      throws IOException {
    CubeValidation parsed = parseAndValidateCube(input, fileName);
    if (!userLutDir.isDirectory() && !userLutDir.mkdirs()) {
      throw new IOException("无法创建 LUT 存储目录");
    }
    String id = "user_" + System.currentTimeMillis() + "_" + (int) (Math.random() * 9000 + 1000);
    String file = id + ".cube";
    File tmp = new File(userLutDir, file + ".tmp");
    File target = new File(userLutDir, file);
    Files.write(tmp.toPath(), parsed.bytes);
    Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING);

    int dim = parsed.size3d >= 2 ? parsed.size3d : parsed.size1d;
    String sub = parsed.size3d >= 2 ? ("3D " + dim + "³ · 自导入") : ("1D " + dim + " · 自导入");
    boolean mono = isLikelyMonochromeName(parsed.title);
    LutEntry entry = new LutEntry(id, parsed.title, sub, "自导入", file, dim, true, mono);

    List<LutEntry> existing = new ArrayList<>(readCatalogFile(new File(userLutDir, "catalog.json"), true));
    existing.add(0, entry);
    writeCatalogFile(new File(userLutDir, "catalog.json"), existing);
    return entry;
  }

  static boolean deleteUserLut(String id, File userLutDir) throws IOException {
    if (id == null || userLutDir == null) return false;
    List<LutEntry> existing = readCatalogFile(new File(userLutDir, "catalog.json"), true);
    List<LutEntry> kept = new ArrayList<>();
    boolean removed = false;
    for (LutEntry e : existing) {
      if (e.id.equals(id)) {
        removed = true;
        File f = new File(userLutDir, e.file);
        if (f.isFile()) f.delete();
      } else {
        kept.add(e);
      }
    }
    if (removed) writeCatalogFile(new File(userLutDir, "catalog.json"), kept);
    return removed;
  }

  static boolean renameUserLut(String id, String newName, File userLutDir) throws IOException {
    if (id == null || userLutDir == null) return false;
    String clean = cleanDisplayName(newName);
    List<LutEntry> existing = readCatalogFile(new File(userLutDir, "catalog.json"), true);
    List<LutEntry> updated = new ArrayList<>();
    boolean changed = false;
    for (LutEntry e : existing) {
      if (e.id.equals(id)) {
        changed = true;
        updated.add(
            new LutEntry(e.id, clean, e.subtitle, e.category, e.file, e.size, true,
                e.monochrome || isLikelyMonochromeName(clean)));
      } else {
        updated.add(e);
      }
    }
    if (changed) writeCatalogFile(new File(userLutDir, "catalog.json"), updated);
    return changed;
  }

  private static boolean isLikelyMonochromeName(String name) {
    String lo = name.toLowerCase(Locale.ROOT);
    return lo.contains("mono") || lo.contains("acros") || lo.contains("b&w") || lo.contains("黑白");
  }

  static List<LutEntry> readCatalogFile(File file, boolean userImported) {
    if (file == null || !file.isFile()) return Collections.emptyList();
    try {
      String text = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
      return parseCatalogJson(text, userImported);
    } catch (Exception ignored) {
      return Collections.emptyList();
    }
  }

  static void writeCatalogFile(File file, List<LutEntry> entries) throws IOException {
    StringBuilder sb = new StringBuilder("[\n");
    for (int i = 0; i < entries.size(); i++) {
      LutEntry e = entries.get(i);
      sb.append("  {\n");
      sb.append("    \"id\": \"").append(escapeJson(e.id)).append("\",\n");
      sb.append("    \"name\": \"").append(escapeJson(e.name)).append("\",\n");
      sb.append("    \"subtitle\": \"").append(escapeJson(e.subtitle)).append("\",\n");
      sb.append("    \"category\": \"").append(escapeJson(e.category)).append("\",\n");
      sb.append("    \"file\": \"").append(escapeJson(e.file)).append("\",\n");
      sb.append("    \"size\": ").append(e.size);
      if (e.monochrome) sb.append(",\n    \"monochrome\": true");
      sb.append("\n  }");
      if (i + 1 < entries.size()) sb.append(',');
      sb.append('\n');
    }
    sb.append("]\n");
    File tmp = new File(file.getParentFile(), file.getName() + ".tmp");
    Files.write(tmp.toPath(), sb.toString().getBytes(StandardCharsets.UTF_8));
    Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
  }

  private static String escapeJson(String s) {
    StringBuilder out = new StringBuilder(s.length());
    for (int i = 0; i < s.length(); i++) {
      char c = s.charAt(i);
      if (c == '\\') out.append("\\\\");
      else if (c == '"') out.append("\\\"");
      else if (c == '\n') out.append("\\n");
      else if (c == '\r') out.append("\\r");
      else if (c == '\t') out.append("\\t");
      else out.append(c);
    }
    return out.toString();
  }

  static List<LutEntry> parseCatalogJson(String text, boolean userImported) {
    List<LutEntry> list = new ArrayList<>();
    Object parsed = new SimpleJson(text).parse();
    if (!(parsed instanceof List<?> arr)) return list;
    for (Object item : arr) {
      if (!(item instanceof Map<?, ?> m)) continue;
      String id = str(m.get("id"));
      String name = str(m.get("name"));
      if (id.isEmpty() || name.isEmpty()) continue;
      String subtitle = str(m.get("subtitle"));
      String category = str(m.get("category"));
      if (category.isEmpty()) category = userImported ? "自导入" : "全部";
      String file = str(m.get("file"));
      if (file.isEmpty()) file = id + ".cube";
      int size = m.get("size") instanceof Number n ? n.intValue() : 33;
      boolean mono = Boolean.TRUE.equals(m.get("monochrome"));
      list.add(new LutEntry(id, name, subtitle, category, file, size, userImported, mono));
    }
    return list;
  }

  private static String str(Object o) {
    return o instanceof String s ? s : "";
  }

  /** Minimal dependency-free JSON reader for catalog arrays. */
  private static final class SimpleJson {
    private final String s;
    private int i;

    SimpleJson(String s) {
      this.s = s == null ? "" : s;
    }

    Object parse() {
      skip();
      if (i >= s.length()) return null;
      return value();
    }

    private Object value() {
      skip();
      if (i >= s.length()) return null;
      char c = s.charAt(i);
      if (c == '{') return obj();
      if (c == '[') return arr();
      if (c == '"') return strVal();
      if (c == 't' && s.startsWith("true", i)) { i += 4; return Boolean.TRUE; }
      if (c == 'f' && s.startsWith("false", i)) { i += 5; return Boolean.FALSE; }
      if (c == 'n' && s.startsWith("null", i)) { i += 4; return null; }
      int start = i;
      while (i < s.length() && "-0123456789.eE+".indexOf(s.charAt(i)) >= 0) i++;
      if (i > start) {
        try { return Double.parseDouble(s.substring(start, i)); }
        catch (NumberFormatException ignored) { return 0; }
      }
      i++;
      return null;
    }

    private Map<String, Object> obj() {
      Map<String, Object> m = new LinkedHashMap<>();
      i++; // {
      skip();
      while (i < s.length() && s.charAt(i) != '}') {
        String k = strVal();
        skip();
        if (i < s.length() && s.charAt(i) == ':') i++;
        Object v = value();
        m.put(k, v);
        skip();
        if (i < s.length() && s.charAt(i) == ',') i++;
        skip();
      }
      if (i < s.length() && s.charAt(i) == '}') i++;
      return m;
    }

    private List<Object> arr() {
      List<Object> a = new ArrayList<>();
      i++; // [
      skip();
      while (i < s.length() && s.charAt(i) != ']') {
        a.add(value());
        skip();
        if (i < s.length() && s.charAt(i) == ',') i++;
        skip();
      }
      if (i < s.length() && s.charAt(i) == ']') i++;
      return a;
    }

    private String strVal() {
      skip();
      if (i >= s.length() || s.charAt(i) != '"') return "";
      i++;
      StringBuilder sb = new StringBuilder();
      while (i < s.length()) {
        char c = s.charAt(i++);
        if (c == '"') break;
        if (c == '\\' && i < s.length()) {
          char esc = s.charAt(i++);
          if (esc == 'n') sb.append('\n');
          else if (esc == 'r') sb.append('\r');
          else if (esc == 't') sb.append('\t');
          else if (esc == 'u' && i + 4 <= s.length()) {
            sb.append((char) Integer.parseInt(s.substring(i, i + 4), 16));
            i += 4;
          } else sb.append(esc);
        } else sb.append(c);
      }
      return sb.toString();
    }

    private void skip() {
      while (i < s.length() && Character.isWhitespace(s.charAt(i))) i++;
    }
  }
}
