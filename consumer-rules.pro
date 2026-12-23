# Applied to every app that uses tonewire on Android.
#
# JNI resolves TonewireJni's native methods by name (native/tonewire_jni.c), which R8
# cannot see: renamed, they fail with UnsatisfiedLinkError in a release build only, and
# only once something tries to make a sound.
-keepclasseswithmembernames,includedescriptorclasses class io.github.andersonkxiass.tonewire.TonewireJni {
    native <methods>;
}
