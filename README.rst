FreePVR
======================================================


**DISCLAIMER**
--------------

My contribution to this fork is in use by me, and tested by me, but its code is GENERATED
BY AN LLM!! I have no reason to believe there is anything wrong with it, outside of possibly
being unoptimized compared to a real human effort, and likely being written weird and
probably unreadable. This truthfully doesn't concern me, at the end of the day I have too 
much stuff on my plate to even start to care enough to try this by hand, and therefore
its maintenance will continue to be AI generated, and in my experience an AI can fix an AI's code
pretty okay. 

Also, the build and install section was also generated in this README, for full transparency.
Everything else is written by me personally, or is re-used from the Mesa README. Credits to the project
also go to the fork this fork forked XD by `freesilicon <https://github.com/freesilicon/mesa>`_. *Thanks for your work guys!*


Upstream Source
---------------

This project is a fork of `Mesa <https://mesa3d.org>`_ - The 3D Graphics Library
Their repository lives at https://gitlab.freedesktop.org/mesa/mesa.


Build & install
---------------

FreePVR is built on Linux for Android ARM64. We only test it on the Pixel 10 Pro,
so other PowerVR devices may or may not work.

`VULKAN_1_4.md <VULKAN_1_4.md>`_ lists the Vulkan features and extensions we have next to the
stock driver, and which conformance tests we ran.

`KNOWN-ISSUES.md <KNOWN-ISSUES.md>`_ lists what we know is broken or weird, mostly because of the
hardware.

You will need:

- The Android SDK, with build-tools 35 or newer
- An Android NDK with API 35 support
- Meson 1.7.0 or newer, and Ninja
- The usual Mesa build dependencies, plus LLVM/Clang 18, the LLVM to
  SPIR-V translator and the SPIR-V tools

On Ubuntu 24.04, this should cover everything but Meson (theirs is too old, grab
it from pip) and the Android bits:

.. code-block:: sh

  $ sudo apt install bison flex glslang-tools git file binutils zip unzip \
      build-essential ninja-build pkg-config libclang-18-dev \
      libclang-common-18-dev libclang-cpp18-dev llvm-18-dev \
      libllvmspirvlib-18-dev libdrm-dev libelf-dev libzstd-dev zlib1g-dev \
      python3-mako python3-packaging python3-yaml python3-venv \
      spirv-headers spirv-tools

Then point it at your SDK/NDK and build:

.. code-block:: sh

  $ export ANDROID_SDK_ROOT=~/Android/Sdk
  $ export ANDROID_NDK_ROOT=~/Android/Sdk/ndk/<version>
  $ bin/freepvr-android-build.sh --build-precomp

Everything lands in ``build-freepvr-android-arm64/dist``:

- ``*.adpkg.zip`` - for apps that can load custom drivers through adrenotools,
  such as GameNative. Import it in the app, no root needed
- ``*-termux-*.tar.gz`` - for Termux. Extract it and point ``VK_ICD_FILENAMES``
  at the included ``freepvr_icd.aarch64.json``
- ``libvulkan_powervr_mesa.so`` - just the driver

Run the script with ``--help`` for more options. For anything else, check out
Mesa's documentation (`docs/install.rst <https://docs.mesa3d.org/install.html>`_).


Support
-------

This software and code is provided WITHOUT WARRANTY OR SUPPORT GUARANTEES. We 
do allow the reporting of bugs, as listed below. However, we make no guarantees
this project will accomplish your goal in a bug-free manner


Bug reports
-----------

If you think something isn't working properly, please file a bug report using
the GitHub Issues tab


Contributing
------------

Contributions are welcome, just submit a PR here on GitHub!
