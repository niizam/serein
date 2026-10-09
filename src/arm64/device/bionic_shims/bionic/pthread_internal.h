// Stand-in for bionic's private bionic/pthread_internal.h, which the libc
// proxy (native_bridge_support/android_api/libc/proxy/pthread_translation.h)
// includes. The proxy only uses pthread_attr_t's fields, which bionic's
// public <pthread.h> defines; the private header isn't part of the NDK.
#pragma once
#include <pthread.h>
