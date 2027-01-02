#pragma once

#include <QString>
#include <atomic>

namespace AnyKeep::RuPunct {

QString restore(const QString &directory, const QString &text, const std::atomic_bool &cancelled);

} // namespace AnyKeep::RuPunct

namespace AnyKeep::Pcs {

QString restore(const QString &directory, const QString &text, const std::atomic_bool &cancelled);

} // namespace AnyKeep::Pcs
