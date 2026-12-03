// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
package app.spektrafilm;

import java.util.Locale;

/** Pure policy for border device brand detection, EXIF formatting, and plate resolution. */
final class DeviceBrandPolicy {
  static final String[][] BRANDS = {
    {"auto", "自动识别（按原片 EXIF）"},
    {"samsung", "Samsung · 三星"},
    {"nikon", "Nikon · 尼康"},
    {"canon", "Canon · 佳能"},
    {"sony", "Sony · 索尼"},
    {"fujifilm", "Fujifilm · 富士"},
    {"leica", "Leica · 徕卡"},
    {"hasselblad", "Hasselblad · 哈苏"},
    {"apple", "Apple · iPhone"},
    {"xiaomi", "Xiaomi · 小米"},
    {"huawei", "HUAWEI · 华为"},
    {"oppo", "OPPO"},
    {"vivo", "vivo"},
    {"google", "Google · Pixel"},
    {"ricoh", "Ricoh · 理光 GR"},
    {"olympus", "OM System · 奥林巴斯"},
    {"panasonic", "LUMIX · 松下"},
    {"pentax", "PENTAX · 宾得"},
    {"sigma", "SIGMA · 适马"},
    {"spektra", "SpektraLens · 光谱徽章"},
    {"canister", "胶卷暗盒（当前胶片）"},
    {"none", "不显示 Logo"}
  };

  private static final String[] REDUNDANT_PREFIXES = {
    "nikon corporation ", "nikon ", "canon ", "sony ", "fujifilm ",
    "leica camera ag ", "leica ", "hasselblad ", "ricoh imaging company, ltd. ",
    "ricoh ", "om digital solutions ", "om system ", "olympus corporation ", "olympus ",
    "panasonic ", "lumix ", "pentax ", "sigma ", "samsung ", "apple ", "xiaomi ",
    "huawei ", "oppo ", "vivo ", "google "
  };

  private DeviceBrandPolicy() {}

  static String[] brandIds() {
    String[] ids = new String[BRANDS.length];
    for (int i = 0; i < BRANDS.length; i++) ids[i] = BRANDS[i][0];
    return ids;
  }

  static String[] brandLabels(String detectedBrandId) {
    String[] labels = new String[BRANDS.length];
    String autoHint = brandShortName(detectedBrandId);
    labels[0] = autoHint.isEmpty() ? BRANDS[0][1] : "自动识别（当前：" + autoHint + "）";
    for (int i = 1; i < BRANDS.length; i++) labels[i] = BRANDS[i][1];
    return labels;
  }

  static String brandLabel(String id, String detectedBrandId) {
    if (id == null || id.isEmpty() || "auto".equals(id)) {
      String autoHint = brandShortName(detectedBrandId);
      return autoHint.isEmpty() ? "自动识别" : "自动 · " + autoHint;
    }
    for (String[] entry : BRANDS) if (entry[0].equals(id)) return entry[1];
    return "自动识别";
  }

  static String brandShortName(String brandId) {
    if (brandId == null) return "";
    return switch (brandId) {
      case "nikon" -> "NIKON";
      case "canon" -> "Canon";
      case "sony" -> "SONY";
      case "fujifilm" -> "FUJIFILM";
      case "leica" -> "Leica";
      case "hasselblad" -> "HASSELBLAD";
      case "ricoh" -> "RICOH";
      case "olympus" -> "OM SYSTEM";
      case "panasonic" -> "LUMIX";
      case "pentax" -> "PENTAX";
      case "sigma" -> "SIGMA";
      case "samsung" -> "SAMSUNG";
      case "apple" -> "Apple";
      case "xiaomi" -> "Xiaomi";
      case "huawei" -> "HUAWEI";
      case "oppo" -> "OPPO";
      case "vivo" -> "vivo";
      case "google" -> "Google";
      case "spektra" -> "SPEKTRALENS";
      case "canister" -> "胶卷暗盒";
      case "none" -> "无";
      default -> "";
    };
  }

  static String detectBrandId(String make, String model) {
    String m = ((make == null ? "" : make) + " " + (model == null ? "" : model))
        .toLowerCase(Locale.ROOT);
    if (m.contains("nikon")) return "nikon";
    if (m.contains("canon")) return "canon";
    if (m.contains("sony") || m.contains("ilce") || m.contains("ilme")) return "sony";
    if (m.contains("fuji") || m.contains("x100") || m.contains("gfx")) return "fujifilm";
    if (m.contains("leica")) return "leica";
    if (m.contains("hasselblad")) return "hasselblad";
    if (m.contains("ricoh") || m.contains("gr iii") || m.contains("gr ii")) return "ricoh";
    if (m.contains("olympus") || m.contains("om digital") || m.contains("om-1")) return "olympus";
    if (m.contains("panasonic") || m.contains("lumix") || m.contains("dc-s")) return "panasonic";
    if (m.contains("pentax")) return "pentax";
    if (m.contains("sigma")) return "sigma";
    if (m.contains("samsung") || m.contains("sm-s") || m.contains("sm-g") || m.contains("sm-f"))
      return "samsung";
    if (m.contains("apple") || m.contains("iphone") || m.contains("ipad")) return "apple";
    if (m.contains("xiaomi") || m.contains("redmi") || m.contains("2403") || m.contains("2501"))
      return "xiaomi";
    if (m.contains("huawei")) return "huawei";
    if (m.contains("oppo") || m.contains("oneplus")) return "oppo";
    if (m.contains("vivo") || m.contains("iqoo")) return "vivo";
    if (m.contains("google") || m.contains("pixel")) return "google";
    return "spektra";
  }

  static String formatDeviceName(String make, String model) {
    return formatDeviceName(make, model, true);
  }

  static String formatDeviceNameForLogo(String make, String model, String logoPref) {
    String resolvedLogo = (logoPref == null || logoPref.isEmpty() || "auto".equals(logoPref))
        ? detectBrandId(make, model)
        : logoPref;
    boolean includeBrand = "canister".equals(resolvedLogo)
        || "none".equals(resolvedLogo)
        || "spektra".equals(resolvedLogo);
    return formatDeviceName(make, model, includeBrand);
  }

  static String formatDeviceName(String make, String model, boolean includeBrand) {
    String mk = make == null ? "" : make.trim();
    String md = model == null ? "" : model.trim();
    if (md.isEmpty() && mk.isEmpty()) return "";
    String up = md.toUpperCase(Locale.ROOT);
    if (up.startsWith("SM-S938")) md = "Galaxy S25 Ultra";
    else if (up.startsWith("SM-S936")) md = "Galaxy S25+";
    else if (up.startsWith("SM-S931")) md = "Galaxy S25";
    else if (up.startsWith("SM-S928")) md = "Galaxy S24 Ultra";
    else if (up.startsWith("SM-S926")) md = "Galaxy S24+";
    else if (up.startsWith("SM-S921")) md = "Galaxy S24";
    else if (up.startsWith("SM-S918")) md = "Galaxy S23 Ultra";
    else if (up.startsWith("SM-S916")) md = "Galaxy S23+";
    else if (up.startsWith("SM-S911")) md = "Galaxy S23";
    else if (up.startsWith("SM-S908")) md = "Galaxy S22 Ultra";
    else if (up.startsWith("SM-F956")) md = "Galaxy Z Fold6";
    else if (up.startsWith("SM-F946")) md = "Galaxy Z Fold5";
    else if (up.equals("ILCE-7M4")) md = "α7 IV";
    else if (up.equals("ILCE-7M3")) md = "α7 III";
    else if (up.equals("ILCE-7RM5")) md = "α7R V";
    else if (up.equals("ILCE-7CM2")) md = "α7C II";
    else if (up.equals("ILCE-7C")) md = "α7C";
    else if (up.equals("ILCE-6700")) md = "α6700";
    else if (up.equals("NIKON Z F")) md = "Z f";
    else if (up.equals("NIKON Z FC")) md = "Z fc";

    String bid = detectBrandId(mk, md);
    String brand = brandShortName(bid);
    if (brand.isEmpty() || "spektra".equals(bid)) {
      brand = mk.isEmpty() ? "SPEKTRALENS" : mk.toUpperCase(Locale.ROOT);
    }
    if (md.isEmpty()) return brand;
    String mdClean = md;
    String mdLo = md.toLowerCase(Locale.ROOT);
    for (String prefix : REDUNDANT_PREFIXES) {
      if (mdLo.startsWith(prefix)) {
        mdClean = md.substring(prefix.length()).trim();
        break;
      }
    }
    if (mdClean.isEmpty()) return brand;
    if (!includeBrand) return mdClean;
    if ("spektra".equals(bid) && mk.isEmpty()) return mdClean;
    if (mdClean.toLowerCase(Locale.ROOT).contains(brand.toLowerCase(Locale.ROOT))) return mdClean;
    return brand + " " + mdClean;
  }

  static String formatShootingParams(
      double focalMm, int focal35mm, double aperture, double shutter, double iso) {
    StringBuilder out = new StringBuilder();
    String f = "";
    if (focal35mm > 0 && (focalMm <= 0.0 || focalMm < 12.0)) {
      f = focal35mm + "mm";
    } else {
      double val = focalMm > 0.0 ? focalMm : focal35mm;
      if (val > 0.0) {
        f = Math.abs(val - Math.round(val)) < 0.05
            ? Math.round(val) + "mm"
            : String.format(Locale.US, "%.1fmm", val);
      }
    }
    appendPart(out, f);
    if (aperture > 0.0) {
      appendPart(
          out,
          Math.abs(aperture - Math.round(aperture)) < 0.05
              ? "f/" + Math.round(aperture)
              : String.format(Locale.US, "f/%.1f", aperture));
    }
    if (shutter > 0.0) {
      if (shutter >= 0.995) {
        appendPart(
            out,
            Math.abs(shutter - Math.round(shutter)) < 0.05
                ? Math.round(shutter) + "s"
                : String.format(Locale.US, "%.1fs", shutter));
      } else {
        long denom = Math.max(1L, Math.round(1.0 / shutter));
        appendPart(out, "1/" + denom + "s");
      }
    }
    if (iso > 0.0) {
      appendPart(out, "ISO " + Math.round(iso));
    }
    return out.toString();
  }

  private static void appendPart(StringBuilder sb, String part) {
    if (part == null || part.isEmpty()) return;
    if (sb.length() > 0) sb.append("  ");
    sb.append(part);
  }
}
