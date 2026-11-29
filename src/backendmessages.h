#pragma once

#include <QCoreApplication>
#include <QString>

// Translate only application-owned text, before adding service or user data.
inline QString sangeTr(const char *source) {
    return QCoreApplication::translate("Backend", source);
}
