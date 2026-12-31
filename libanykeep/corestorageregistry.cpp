#include "corestorageregistry.h"

#include "notemanager.h"
#include "ptfstorage.h"

#include <memory>

namespace AnyKeep {

void registerCoreStorages()
{
    NoteManager::instance()->registerStorageType(PTFStorage::storageId, [](const StorageInstance &item) {
        return item.id.isEmpty() ? std::make_unique<PTFStorage>() : std::make_unique<PTFStorage>(item);
    });
}

} // namespace AnyKeep
