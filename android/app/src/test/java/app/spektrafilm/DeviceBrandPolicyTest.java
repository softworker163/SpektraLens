// SPDX-License-Identifier: GPL-3.0-or-later
package app.spektrafilm;

public final class DeviceBrandPolicyTest {
  public static void main(String[] args) {
    assertEq("samsung", DeviceBrandPolicy.detectBrandId("samsung", "SM-S9280"));
    assertEq("nikon", DeviceBrandPolicy.detectBrandId("NIKON CORPORATION", "NIKON Z f"));
    assertEq("sony", DeviceBrandPolicy.detectBrandId("SONY", "ILCE-7M4"));
    assertEq("leica", DeviceBrandPolicy.detectBrandId("Leica Camera AG", "LEICA M11"));
    assertEq("apple", DeviceBrandPolicy.detectBrandId("Apple", "iPhone 16 Pro"));
    assertEq("spektra", DeviceBrandPolicy.detectBrandId("", ""));

    assertEq("SAMSUNG Galaxy S24 Ultra", DeviceBrandPolicy.formatDeviceName("samsung", "SM-S9280"));
    assertEq("NIKON Z f", DeviceBrandPolicy.formatDeviceName("NIKON CORPORATION", "NIKON Z f"));
    assertEq("SONY α7 IV", DeviceBrandPolicy.formatDeviceName("SONY", "ILCE-7M4"));
    assertEq("Apple iPhone 16 Pro", DeviceBrandPolicy.formatDeviceName("Apple", "iPhone 16 Pro"));

    assertEq("Galaxy S24 Ultra",
        DeviceBrandPolicy.formatDeviceNameForLogo("samsung", "SM-S9280", "auto"));
    assertEq("Z f",
        DeviceBrandPolicy.formatDeviceNameForLogo("NIKON CORPORATION", "NIKON Z f", "auto"));
    assertEq("α7 IV",
        DeviceBrandPolicy.formatDeviceNameForLogo("SONY", "ILCE-7M4", "sony"));
    assertEq("iPhone 16 Pro",
        DeviceBrandPolicy.formatDeviceNameForLogo("Apple", "iPhone 16 Pro", "auto"));
    assertEq("M11",
        DeviceBrandPolicy.formatDeviceNameForLogo("Leica Camera AG", "LEICA M11", "leica"));
    assertEq("NIKON Z f",
        DeviceBrandPolicy.formatDeviceNameForLogo("NIKON CORPORATION", "NIKON Z f", "none"));
    assertEq("SAMSUNG Galaxy S24 Ultra",
        DeviceBrandPolicy.formatDeviceNameForLogo("samsung", "SM-S9280", "canister"));
    assertEq("DJI FC8482",
        DeviceBrandPolicy.formatDeviceNameForLogo("DJI", "FC8482", "auto"));

    assertEq("23mm  f/1.7  1/250s  ISO 50",
        DeviceBrandPolicy.formatShootingParams(6.3, 23, 1.7, 0.004, 50));
    assertEq("50mm  f/2  2s  ISO 400",
        DeviceBrandPolicy.formatShootingParams(50.0, 50, 2.0, 2.0, 400));
    System.out.println("DeviceBrandPolicyTest PASSED");
  }

  private static void assertEq(String expected, String actual) {
    if (!expected.equals(actual)) {
      throw new AssertionError("Expected [" + expected + "] but got [" + actual + "]");
    }
  }
}
