// SPDX-License-Identifier: Apache-2.0
#include "pldm_model.hpp"

#include <libpldm/entity.h>
#include <libpldm/platform.h>
#include <libpldm/state_set.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>

namespace pldm::nic
{
namespace
{
constexpr uint16_t networkControllerEntity = 144;
constexpr uint16_t networkConnectorEntity = 299;
constexpr uint16_t ethernetPortEntity = 300;

template <typename T> T readLe(const uint8_t* bytes)
{
    T value{};
    std::memcpy(&value, bytes, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    if constexpr (sizeof(T) == 2)
    {
        value = __builtin_bswap16(value);
    }
    else if constexpr (sizeof(T) == 4)
    {
        value = __builtin_bswap32(value);
    }
#endif
    return value;
}

bool isDescendant(const Entity& root, const Entity& target,
                  const std::vector<EntityAssociation>& associations,
                  std::set<std::tuple<uint16_t, uint16_t, uint16_t>>& visited)
{
    if (root == target)
    {
        return true;
    }
    auto key = std::make_tuple(root.type, root.instance, root.container);
    if (!visited.insert(key).second)
    {
        return false;
    }
    for (const auto& association : associations)
    {
        if (association.associationType != 0 || association.parent != root)
        {
            continue;
        }
        for (const Entity& child : association.children)
        {
            if (isDescendant(child, target, associations, visited))
            {
                return true;
            }
        }
    }
    return false;
}

// Runtime ports require sensor descriptors. An association can name a port
// before those descriptors appear, so use all known Entity identities for
// counting and ambiguity checks, without creating runtime objects.
std::vector<Entity> knownPortEntities(const PldmEndpoint& endpoint)
{
    std::vector<Entity> knownPorts;
    const auto rememberPort = [&knownPorts](const Entity& entity) {
        if (entity.type == ethernetPortEntity &&
            std::find(knownPorts.begin(), knownPorts.end(), entity) ==
                knownPorts.end())
        {
            knownPorts.push_back(entity);
        }
    };
    for (const auto& port : endpoint.ports)
    {
        rememberPort(port.entity);
    }
    for (const auto& sensor : endpoint.numericSensors)
    {
        rememberPort(
            {sensor.entityType, sensor.entityInstance, sensor.containerId});
    }
    for (const auto& sensor : endpoint.stateSensors)
    {
        rememberPort(
            {sensor.entityType, sensor.entityInstance, sensor.containerId});
    }
    for (const auto& association : endpoint.associations)
    {
        rememberPort(association.parent);
        for (const Entity& child : association.children)
        {
            rememberPort(child);
        }
    }
    return knownPorts;
}

// Media temperature PDRs observed on BCM957608 firmware: the network
// connector (299) on 2x200G and the Connector itself (185) on 1x400G.
bool isMediaTemperature(const NumericSensor& sensor)
{
    return sensor.baseUnit == PLDM_SENSOR_UNIT_DEGRESS_C &&
           (sensor.entityType == networkConnectorEntity ||
            sensor.entityType == PLDM_ENTITY_CONNECTOR);
}

std::optional<Entity> associatedPort(
    const Entity& media, const std::vector<EntityAssociation>& associations,
    const std::vector<Entity>& knownPorts)
{
    const auto descendant =
        [&associations](const Entity& root, const Entity& target) {
            std::set<std::tuple<uint16_t, uint16_t, uint16_t>> visited;
            return isDescendant(root, target, associations, visited);
        };
    const auto portsWithin = [&knownPorts, &descendant](const Entity& root) {
        return std::count_if(knownPorts.begin(), knownPorts.end(),
                             [&root, &descendant](const Entity& port) {
                                 return descendant(root, port);
                             });
    };
    // A logical member identifies the media/Port only when its physical
    // subtree holds no other Port; e.g. the add-in card holds every one.
    const auto mediaMember = [&](const Entity& member) {
        return (descendant(member, media) || descendant(media, member)) &&
               portsWithin(member) == 0;
    };
    std::optional<Entity> match;
    for (const Entity& port : knownPorts)
    {
        const auto portMember = [&](const Entity& member) {
            return descendant(member, port) && portsWithin(member) == 1;
        };
        bool related = descendant(port, media);
        for (const auto& logical : associations)
        {
            if (logical.associationType == 0)
            {
                continue;
            }
            bool containsMediaBranch = mediaMember(logical.parent);
            bool containsPortBranch = portMember(logical.parent);
            for (const Entity& child : logical.children)
            {
                containsMediaBranch |= mediaMember(child);
                containsPortBranch |= portMember(child);
            }
            related |= containsMediaBranch && containsPortBranch;
        }
        if (!related)
        {
            continue;
        }
        // Never guess by instance number when multiple ports match.
        if (match && *match != port)
        {
            return std::nullopt;
        }
        match = port;
    }
    return match;
}
} // namespace

bool typeSupported(const std::array<uint8_t, 8>& types, uint8_t type)
{
    return type < 64 && (types[type / 8] & (1U << (type % 8))) != 0;
}

double decodeRawReading(uint8_t dataSize, const uint8_t* bytes, size_t length)
{
    if (bytes == nullptr)
    {
        throw std::invalid_argument("null sensor reading");
    }
    switch (dataSize)
    {
        case PLDM_SENSOR_DATA_SIZE_UINT8:
            if (length < 1)
                break;
            return bytes[0];
        case PLDM_SENSOR_DATA_SIZE_SINT8:
            if (length < 1)
                break;
            return static_cast<int8_t>(bytes[0]);
        case PLDM_SENSOR_DATA_SIZE_UINT16:
            if (length < 2)
                break;
            return readLe<uint16_t>(bytes);
        case PLDM_SENSOR_DATA_SIZE_SINT16:
            if (length < 2)
                break;
            return static_cast<int16_t>(readLe<uint16_t>(bytes));
        case PLDM_SENSOR_DATA_SIZE_UINT32:
            if (length < 4)
                break;
            return readLe<uint32_t>(bytes);
        case PLDM_SENSOR_DATA_SIZE_SINT32:
            if (length < 4)
                break;
            return static_cast<int32_t>(readLe<uint32_t>(bytes));
        default:
            throw std::invalid_argument("unsupported PLDM sensor data size");
    }
    throw std::invalid_argument("truncated PLDM sensor reading");
}

double applyUnitConversion(const NumericSensor& sensor, double rawValue)
{
    const double converted = (rawValue * sensor.resolution) + sensor.offset;
    return converted * std::pow(10.0, sensor.unitModifier);
}

void buildRuntimeModel(PldmEndpoint& endpoint)
{
    endpoint.controller.reset();
    endpoint.ports.clear();

    for (size_t i = 0; i < endpoint.numericSensors.size(); ++i)
    {
        const NumericSensor& sensor = endpoint.numericSensors[i];
        if (sensor.entityType == networkControllerEntity &&
            sensor.baseUnit == PLDM_SENSOR_UNIT_DEGRESS_C)
        {
            if (!endpoint.controller)
            {
                endpoint.controller = ControllerModel{
                    Entity{sensor.entityType, sensor.entityInstance,
                           sensor.containerId},
                    std::nullopt, std::nullopt};
            }
            endpoint.controller->temperatureSensor = i;
        }
        if (sensor.entityType == ethernetPortEntity)
        {
            auto found = std::find_if(
                endpoint.ports.begin(), endpoint.ports.end(),
                [&sensor](const PortModel& port) {
                    return port.entity.instance == sensor.entityInstance;
                });
            if (found == endpoint.ports.end())
            {
                endpoint.ports.push_back(
                    PortModel{sensor.entityInstance,
                              Entity{sensor.entityType, sensor.entityInstance,
                                     sensor.containerId},
                              0, std::nullopt, std::nullopt, std::nullopt,
                              TemperatureSource::none, false});
                found = std::prev(endpoint.ports.end());
            }
            if (sensor.baseUnit == PLDM_SENSOR_UNIT_BITS &&
                sensor.rateUnit == PLDM_RATE_UNIT_PER_SECOND)
            {
                found->linkSpeedSensor = i;
            }
        }
    }

    for (size_t i = 0; i < endpoint.stateSensors.size(); ++i)
    {
        const StateSensor& sensor = endpoint.stateSensors[i];
        if (sensor.entityType == networkControllerEntity)
        {
            if (!endpoint.controller)
            {
                endpoint.controller = ControllerModel{
                    Entity{sensor.entityType, sensor.entityInstance,
                           sensor.containerId},
                    std::nullopt, std::nullopt};
            }
            endpoint.controller->stateSensor = i;
        }
        if (sensor.entityType == ethernetPortEntity)
        {
            auto found = std::find_if(
                endpoint.ports.begin(), endpoint.ports.end(),
                [&sensor](const PortModel& port) {
                    return port.entity.instance == sensor.entityInstance;
                });
            if (found == endpoint.ports.end())
            {
                endpoint.ports.push_back(
                    PortModel{sensor.entityInstance,
                              Entity{sensor.entityType, sensor.entityInstance,
                                     sensor.containerId},
                              0, std::nullopt, std::nullopt, std::nullopt,
                              TemperatureSource::none, false});
                found = std::prev(endpoint.ports.end());
            }
            if (std::any_of(sensor.stateSets.begin(), sensor.stateSets.end(),
                            [](const StateSetDescriptor& set) {
                                return set.stateSetId ==
                                       PLDM_STATE_SET_LINK_STATE;
                            }))
            {
                found->stateSensor = i;
            }
        }
    }

    // Collect every temperature candidate before choosing, so the result does
    // not depend on PDR order. Priority: direct, association, unique Port.
    std::vector<std::vector<size_t>> direct(endpoint.ports.size());
    std::vector<std::vector<size_t>> associated(endpoint.ports.size());
    const auto known = knownPortEntities(endpoint);
    for (size_t i = 0; i < endpoint.numericSensors.size(); ++i)
    {
        const NumericSensor& sensor = endpoint.numericSensors[i];
        if (sensor.entityType == ethernetPortEntity &&
            sensor.baseUnit == PLDM_SENSOR_UNIT_DEGRESS_C)
        {
            auto port = std::find_if(
                endpoint.ports.begin(), endpoint.ports.end(),
                [&sensor](const PortModel& candidate) {
                    return candidate.entity.instance == sensor.entityInstance;
                });
            if (port != endpoint.ports.end())
            {
                direct[port - endpoint.ports.begin()].push_back(i);
            }
            continue;
        }
        if (!isMediaTemperature(sensor))
        {
            continue;
        }
        const Entity media{sensor.entityType, sensor.entityInstance,
                           sensor.containerId};
        auto portEntity = associatedPort(media, endpoint.associations, known);
        if (!portEntity)
        {
            continue;
        }
        auto port = std::find_if(endpoint.ports.begin(), endpoint.ports.end(),
                                 [&portEntity](const PortModel& candidate) {
                                     return candidate.entity == *portEntity;
                                 });
        if (port != endpoint.ports.end())
        {
            associated[port - endpoint.ports.begin()].push_back(i);
        }
    }

    const auto assign =
        [&endpoint](PortModel& port, size_t sensor, TemperatureSource source) {
            port.temperatureSensor = sensor;
            port.temperatureSource = source;
            port.mediaContainerId =
                source == TemperatureSource::direct
                    ? uint16_t{}
                    : endpoint.numericSensors[sensor].containerId;
        };
    for (size_t p = 0; p < endpoint.ports.size(); ++p)
    {
        PortModel& port = endpoint.ports[p];
        const auto& candidates = direct[p].empty() ? associated[p] : direct[p];
        if (candidates.size() == 1)
        {
            assign(port, candidates.front(),
                   direct[p].empty() ? TemperatureSource::association
                                     : TemperatureSource::direct);
        }
        else if (candidates.size() > 1)
        {
            port.temperatureConflict = true;
        }
    }

    // Some firmware (e.g. BCM957608-P1400GDF00) omits every Port-to-media
    // association. With exactly one known Port and one media temperature PDR
    // there is no choice to make; this is not proof of the PDR semantics.
    if (known.size() == 1 && endpoint.ports.size() == 1 &&
        !endpoint.ports.front().temperatureSensor &&
        !endpoint.ports.front().temperatureConflict)
    {
        std::vector<size_t> media;
        for (size_t i = 0; i < endpoint.numericSensors.size(); ++i)
        {
            if (isMediaTemperature(endpoint.numericSensors[i]))
            {
                media.push_back(i);
            }
        }
        if (media.size() == 1)
        {
            assign(endpoint.ports.front(), media.front(),
                   TemperatureSource::uniquePort);
        }
    }

    std::sort(endpoint.ports.begin(), endpoint.ports.end(),
              [](const PortModel& lhs, const PortModel& rhs) {
                  return lhs.number < rhs.number;
              });
}

double portTemperature(const PldmEndpoint& endpoint, const PortModel& port)
{
    const double unavailable = std::numeric_limits<double>::quiet_NaN();
    if (!port.hasTemperatureSensor())
    {
        return unavailable;
    }
    const NumericSensor& sensor =
        endpoint.numericSensors.at(*port.temperatureSensor);
    return sensor.available ? sensor.currentValue.value_or(unavailable)
                            : unavailable;
}

bool shouldRediscoverOptical(const PldmEndpoint& endpoint,
                             std::chrono::steady_clock::duration sinceDiscovery)
{
    if (sinceDiscovery < std::chrono::seconds(30))
    {
        return false;
    }
    return std::any_of(endpoint.ports.begin(), endpoint.ports.end(),
                       [&endpoint](const PortModel& port) {
                           return !std::isfinite(
                               portTemperature(endpoint, port));
                       });
}

std::string sanitizeName(const std::string& value)
{
    std::string result;
    result.reserve(value.size());
    for (unsigned char c : value)
    {
        result.push_back(
            std::isalnum(c) || c == '_' ? static_cast<char>(c) : '_');
    }
    return result.empty() ? "Unknown" : result;
}

std::string temperatureSourceName(TemperatureSource source)
{
    switch (source)
    {
        case TemperatureSource::direct:
            return "Direct";
        case TemperatureSource::association:
            return "Association";
        case TemperatureSource::uniquePort:
            return "UniquePort";
        case TemperatureSource::none:
            break;
    }
    return "None";
}

} // namespace pldm::nic
