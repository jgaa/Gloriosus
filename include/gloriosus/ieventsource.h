#pragma once

#include "events.h"
#include <QObject>
#include <QMetaType>

namespace gloriosus {

/** @brief Local event delivery boundary; a remote proxy may publish the same events.
 *  Connect before querying initial state. Notifications invalidate snapshots;
 *  transient output is ordered per execution. Do not block signal handlers.
 */
class IEventSource : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

signals:
    /** @brief Published on the source's owning thread. */
    void eventReceived(const gloriosus::BackendEvent& event);
};

} // namespace gloriosus

Q_DECLARE_METATYPE(gloriosus::BackendEvent)
