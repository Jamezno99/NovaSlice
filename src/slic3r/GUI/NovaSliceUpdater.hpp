#pragma once

#include <string>

namespace Slic3r { namespace GUI { namespace NovaSliceUpdater {

// NovaSlice's updates are the releases of its GitHub repository. Each build the CI publishes is a release tagged
// "build-<UTC commit time, YYYYMMDDHHMMSS>-<7-digit commit>", holding the installers for Windows and macOS, and the
// app knows its own tag. A release newer than the app's, with an installer for this computer, is an update.

// This app's release tag, or empty for a build made outside the CI.
std::string build_tag();

// Looks for an update and offers it: on Windows the installer is downloaded and run, on macOS the new app replaces
// this one and starts. `by_user`: the person asked, so "no update" and failures are told, and a skipped update is
// offered again.
void check(bool by_user);

}}} // namespace Slic3r::GUI::NovaSliceUpdater
