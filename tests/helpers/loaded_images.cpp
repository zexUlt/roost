#include "helpers/loaded_images.hpp"

#include <QFileInfo>

#ifdef Q_OS_MACOS
#include <mach-o/dyld.h>
#else
#include <link.h>
#endif

namespace roost::testing {

QStringList LoadedImages() {
    QStringList images;
#ifdef Q_OS_MACOS
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        images.append(QString::fromUtf8(_dyld_get_image_name(i)));
    }
#else
    // The callback of dl_iterate_phdr gets one object at a time; the main
    // program has an empty name.
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* data) {
            auto* list = static_cast<QStringList*>(data);
            if (info->dlpi_name != nullptr && info->dlpi_name[0] != '\0') {
                list->append(QString::fromUtf8(info->dlpi_name));
            }
            return 0;
        },
        &images);
#endif
    return images;
}

QStringList LoadedImagesNamed(const QString& part) {
    QStringList named;
    for (const QString& image : LoadedImages()) {
        if (QFileInfo(image).fileName().contains(part)) {
            named.append(image);
        }
    }
    return named;
}

}  // namespace roost::testing
