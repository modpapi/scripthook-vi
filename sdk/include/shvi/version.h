/*
 * ScriptHook VI - SDK release version.
 *
 * The version of the SDK these headers come from: the same x.y.z as the release
 * (shvi-sdk-x.y.z), the shvi CLI and project(VERSION) in the top CMakeLists.txt.
 * The release workflow refuses to publish when they disagree.
 *
 * Not the plugin ABI: a mod loads on any host with the same SHVI_ABI_MAJOR and an
 * SHVI_ABI_MINOR at least as new as the one it was built with (see shvi.h).
 */
#ifndef SHVI_VERSION_H
#define SHVI_VERSION_H

#define SHVI_SDK_VERSION_MAJOR 0
#define SHVI_SDK_VERSION_MINOR 1
#define SHVI_SDK_VERSION_PATCH 0
#define SHVI_SDK_VERSION_STRING "0.1.0"

#endif /* SHVI_VERSION_H */
