#pragma once

#include <QString>
#include <QStringList>

namespace roost::testing {

// The paths of the images (executable, shared libraries, modules) loaded in
// this process, as the loader of the OS has them: _dyld_get_image_name on
// macOS, dl_iterate_phdr on Linux. Not what Qt thinks it loaded.
QStringList LoadedImages();

// The images whose file name contains `part`: LoadedImagesNamed("QtCore") are
// the copies of QtCore in the process (libQt6Core.so.6 on Linux).
QStringList LoadedImagesNamed(const QString& part);

}  // namespace roost::testing
