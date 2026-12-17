// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pldm::nic
{

struct Entity
{
    uint16_t type{};
    uint16_t instance{};
    uint16_t container{};

    bool operator==(const Entity&) const = default;
};

struct EntityAssociation
{
    uint16_t containerId{};
    uint8_t associationType{};
    Entity parent;
    std::vector<Entity> children;
};

struct StateSetDescriptor
{
    uint16_t stateSetId{};
    std::vector<uint8_t> possibleStates;
    uint8_t operationalState{};
    uint8_t presentState{};
    uint8_t previousState{};
    uint8_t eventState{};
};

struct FruInfo
{
    uint16_t recordSetId{};
    std::string manufacturer;
    std::string partNumber;
    std::string serialNumber;
    std::string sku;
    std::string version;
    bool valid{};

    bool operator==(const FruInfo&) const = default;
};

struct NumericSensor
{
    uint16_t sensorId{};
    uint16_t entityType{};
    uint16_t entityInstance{};
    uint16_t containerId{};
    uint8_t baseUnit{};
    int8_t unitModifier{};
    uint8_t rateUnit{};
    uint8_t dataSize{};
    double resolution{};
    double offset{};
    double updateInterval{};
    std::optional<double> warningHigh;
    std::optional<double> warningLow;
    std::optional<double> criticalHigh;
    std::optional<double> criticalLow;
    std::optional<double> fatalHigh;
    std::optional<double> fatalLow;
    std::optional<double> currentValue;
    bool available{};
};

struct StateSensor
{
    uint16_t sensorId{};
    uint16_t entityType{};
    uint16_t entityInstance{};
    uint16_t containerId{};
    std::vector<StateSetDescriptor> stateSets;
};

struct PdrRecord
{
    uint32_t handle{};
    uint8_t type{};
    std::vector<uint8_t> data;

    bool operator==(const PdrRecord&) const = default;
};

struct ControllerModel
{
    Entity entity;
    std::optional<size_t> temperatureSensor;
    std::optional<size_t> stateSensor;
};

// How a port's temperature sensor was chosen, for on-target diagnosis.
enum class TemperatureSource
{
    none,
    direct,      // Ethernet Port temperature PDR
    association, // media PDR linked to the Port by Entity Associations
    uniquePort,  // the only media PDR on a terminus with exactly one Port
};

struct PortModel
{
    uint16_t number{};
    Entity entity;
    uint16_t mediaContainerId{};
    std::optional<size_t> temperatureSensor;
    std::optional<size_t> linkSpeedSensor;
    std::optional<size_t> stateSensor;
    TemperatureSource temperatureSource{TemperatureSource::none};
    // Several candidates matched, so none was chosen.
    bool temperatureConflict{};

    // PDR presence, independent of the latest poll result or sensor ID.
    bool hasTemperatureSensor() const
    {
        return temperatureSensor.has_value();
    }
};

struct PldmEndpoint
{
    uint32_t network{};
    uint8_t eid{};
    uint8_t tid{};
    std::array<uint8_t, 8> supportedTypes{};
    uint32_t pdrRecordCount{};
    uint32_t pdrRepositorySize{};
    FruInfo fru;
    std::vector<PdrRecord> pdrs;
    std::vector<EntityAssociation> associations;
    std::vector<NumericSensor> numericSensors;
    std::vector<StateSensor> stateSensors;
    std::optional<ControllerModel> controller;
    std::vector<PortModel> ports;
};

bool typeSupported(const std::array<uint8_t, 8>& types, uint8_t type);
double decodeRawReading(uint8_t dataSize, const uint8_t* bytes, size_t length);
double applyUnitConversion(const NumericSensor& sensor, double rawValue);
void buildRuntimeModel(PldmEndpoint& endpoint);
// Missing temperature PDRs and unread/unavailable sensors yield NaN.
double portTemperature(const PldmEndpoint& endpoint, const PortModel& port);
// Retry missing/unavailable Optical sensors without refreshing healthy ports.
bool shouldRediscoverOptical(
    const PldmEndpoint& endpoint,
    std::chrono::steady_clock::duration sinceDiscovery);
std::string sanitizeName(const std::string& value);
std::string temperatureSourceName(TemperatureSource source);

} // namespace pldm::nic
