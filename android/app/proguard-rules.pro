# Keep all JNI native entrypoints and signatures used by bridge.cpp
-keepclasseswithmembernames,includedescriptorclasses class * {
    native <methods>;
}
-keep class app.spektrafilm.NativeEngine { *; }

# Keep custom View constructors used by Android inflation / reflection
-keepclasseswithmembers class * extends android.view.View {
    public <init>(android.content.Context);
    public <init>(android.content.Context, android.util.AttributeSet);
    public <init>(android.content.Context, android.util.AttributeSet, int);
}

# Preserve readable stack traces for diagnostics
-keepattributes SourceFile,LineNumberTable

# Keep readable class/member names (open-source GPL build) while retaining R8 code/resource shrinking
# to avoid heuristic dropper/obfuscation false positives in Google Play Protect.
-dontobfuscate

# compileOnly annotations in exifinterface
-dontwarn androidx.annotation.**
