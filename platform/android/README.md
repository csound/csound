Csound for Android
=======================================

Csound for Android consists of the Csound library, dedicated
OpenSL audio backends, a java interface, some selected
plugin libraries, and some test/example applications.

The following are the required toolchain components to build Csound:

- Android Studio: https://developer.android.com/studio/index.html.

- CMake on `PATH` to generate the native release version header.

- Android Native Development Kit (NDK):
http://developer.android.com/tools/sdk/ndk/index.html.

Directories
----------

* CsoundAndroid: Android Csound JNI and java interface sources
* CsoundForAndroid: Android Studio projects (CsoundAndroid and CsoundAndroidExamples)
* docs: documentation


Build Instructions
----------------

Run these commands from `platform/android/`.

Before building, make sure ANDROID_NDK_ROOT contains the path to the
installed NDK. The variable NDK_MODULE_PATH should also be set to
the location of the NDK modules (libraries) that will be used in the
build.

```
$ sh downloadDependencies.sh
$ cd CsoundAndroid
$ sh build.sh
```

Once this is run, the JNI libs are located in ./CsoundAndroid/libs and
the Java sources in ./CsoundAndroid/src. These can be imported into
an Android Studio project.

`Android.mk` regenerates the parser when its grammar changes, including when
calling `ndk-build` directly. Bison must be on `PATH`, or set
`CSOUND_BISON=/path/to/bison` when calling the build. Generated parser files in
`CsoundAndroid/jni` are local build output and are not checked into Git.

Alternatively, running the `update.sh` script updates the
CsoundAndroid project on CsoundForAndroid. This should then be
ready to be used in an Android Studio application.
Just add it as a dependency.


Release Script
----

The `release.sh` can be used to create a release package containing
the CsoundForAndroid Android Studio project.
