# PLDM over MCTP NIC service

The daemon discovers PLDM Base, FRU and Platform capabilities from an externally
supplied MCTP Network/EID pair. It walks the complete PDR repository, builds
controller/port topology, polls dynamically discovered numeric and state
sensors, exports the result on D-Bus and updates Entity Manager-created
ExternalSensor objects.

The MiTAC MCTP endpoint manager loads `libmctp-pldm-nic-driver.so`; its
`attachDevice()` implementation calls `AddEndpoint` for endpoints advertising
MCTP message type `0x01` and calls `RemoveEndpoint` when the endpoint goes away.
Neither process removes its D-Bus state on SIGTERM, so a restart behaves like a
crash. The driver keeps the two in sync as follows:

- Before the first registration with a PLDM NIC service instance (identified
  by the unique name owning `xyz.openbmc_project.PLDMMctpNIC`), the driver
  calls `RemoveAllEndpoints`, and registers only once that succeeded. This
  drops endpoints left by a previous engine instance, including EIDs that no
  longer exist. The driver tries this when the engine starts; NIC sensors are
  absent until the engine has enumerated the endpoints again.
- `runTask()` runs every 5 seconds and calls `AddEndpoint` again when the
  previous attempt failed or the endpoints were cleared since. A restarted PLDM
  NIC service has a new unique name, so it is cleared (it is empty anyway) and
  every endpoint registers again. `AddEndpoint` is idempotent.
- A failed or timed-out `AddEndpoint` may still have been applied, so an
  endpoint that sent one always sends `RemoveEndpoint` when it goes away. The
  removal is addressed to the unique name the `AddEndpoint` went to, so it
  cannot reach a restarted service. It does not wait for the reply, so a slow
  service does not block host power-off handling, but it waits up to 200 ms
  for the request to leave the local write queue, because nothing else
  processes the connection once the last endpoint is gone. (It still waits
  for the driver mutex, and may have to reconnect.)
- All calls of the driver go through one private system-bus connection that
  the driver owns (created with `new_system()`, serialized by a mutex).
  Requests on one connection reach the service in order, so a request that
  timed out but is still delivered can never overtake a later one (for
  example an old clear removing a newer registration). Do not use
  `new_default()` here: another loaded plugin may process the cached default
  connection from a different event-loop thread. If the connection is lost,
  the driver opens a new one and clears before registering again.
- The calls of one registration (owner lookup, clear and `AddEndpoint`)
  share a 2-second budget for waiting on replies. Waiting for the driver
  mutex, connecting and authenticating a new connection, and scheduling
  delays are not part of it, so this is not a hard limit. After a failed call
  the driver skips all D-Bus calls for 30 seconds, so a slow service costs
  about one budget per interval instead of one per endpoint.

Limits (accepted):

- The driver assumes it is the only client managing the service's endpoint
  list. Stale endpoints are only cleared while the engine runs: if it does not
  restart, they remain.
- A removal that could not be written within 200 ms, or was lost with the
  connection, is repaired by the next registration, which may only happen at
  the next host power-on.
- Because removals do not wait for the reply, a removal the service rejects
  is not repaired. `RemoveEndpoint` itself ignores unknown endpoints.
- Ordering is only guaranteed within one connection. After a reconnect, a
  request on the previous connection whose outcome is unknown is not fenced
  by the service and may still remove newer registrations; the driver does
  not recover from that. A healthy broker normally delivers such a request
  before the new ones, but this is not guaranteed, and how often it happens
  on the target has not been measured. Guarding against it would need a
  service-side session or operation generation.

Manual discovery remains available for debugging:

```sh
busctl call xyz.openbmc_project.PLDMMctpNIC \
  /xyz/openbmc_project/pldm/nic \
  xyz.openbmc_project.PLDM.NIC.Manager AddEndpoint uys 1 8 NIC0
```

No production path executes `mctp-client`, `pldmtool`, `ncsi-cmd`, or another
shell utility.

The local libpldm headers declare `encode_get_pdr_repository_info_req()`, but
the image's libpldm shared library does not export that symbol. That request has
no payload, so the client uses the local `pack_pldm_header()` API for this one
command and continues to use libpldm for its response and all other supported
encoders/decoders.

## D-Bus object layout and Entity Manager rescans

Each endpoint is published under `/xyz/openbmc_project/pldm/nic/net<N>_eid<E>`:

| Object path                | Interfaces                                   | Changes |
| -------------------------- | -------------------------------------------- | ------- |
| `net<N>_eid<E>`            | `PLDM.NIC.Endpoint`, `Inventory.Decorator.Asset` | every poll (`LastError`, `Ready`, ...) |
| `net<N>_eid<E>/fru`        | `PLDM.NIC.FRU` (probed by Entity Manager)    | discovery only |
| `net<N>_eid<E>/controller0`| `PLDM.NIC.Controller`                        | every poll |
| `net<N>_eid<E>/port<P>`    | `PLDM.NIC.Port`                              | every poll |
| `net<N>_eid<E>/port<P>/configuration` | `PLDM.NIC.Port.Configuration` (probed) | discovery only |

Entity Manager registers a `PropertiesChanged` match on the object *path* of
every object that satisfied one of its Probe interfaces, and that match covers
all interfaces on the path (`perform_scan.cpp`, `registerCallback`). Every
signal starts a full rescan (`GetAll` on every probed object) followed by a
rewrite of `/var/configuration/system.json`. When the probed `FRU` and
`Port.Configuration` interfaces shared a path with the telemetry interfaces,
the 3-second poll (including NaN readings, which sdbusplus never treats as
unchanged) kept Entity Manager rescanning continuously, which saturated the BMC
CPU and flash and made `ipmitool sensor list` take minutes. The probed
interfaces therefore live on child objects of their own. The `FRU` interface
repeats `NetID` and `EID`, because Entity Manager resolves `$NetID` / `$EID`
templates from the interfaces present on the probed path only.

`Temperature` and `MediaTemperature` are only re-published when the value
actually changes (NaN to NaN counts as unchanged), so an unavailable reading
does not emit a signal on every poll.

Entity Manager keeps every path match it has registered for the lifetime of
its process. When this daemon is hot-swapped on a running BMC, Entity Manager
still watches the old `net<N>_eid<E>` and `port<P>` paths until it is
restarted, so restart `xyz.openbmc_project.EntityManager` after deploying the
new daemon (a reboot with a new image does not have this problem).

## Per-port Optical temperature configuration

`mitac_ocpnic_pldm_mctp_temperature.json` supplies NIC inventory and the ASIC
ExternalSensor. `mitac_ocpnic_pldm_mctp_optical_temperature.json` is a single
template instantiated once for each matching
`xyz.openbmc_project.PLDM.NIC.Port.Configuration` interface, published on the
`port<P>/configuration` child object of each port.
No per-EID or single/dual-port configuration files are required.

The Optical template uses Entity Manager's optional `ConfigurationParent`
extension to publish only its Exposes beneath the existing NIC inventory:
`/xyz/openbmc_project/inventory/system/board/Broadcom_BCM57608_NIC_<NetID>_<EID>`.
It does not create another Inventory Item/Board, root decorators, AddObject
method, or topology entry. The real NIC still supplies inventory and ASIC
configuration. Optical sensors retain their names and remain associated with
the NIC, without appearing as separate boards in the Web UI Inventory page.
Records without ConfigurationParent retain normal Entity Manager behavior.

The Optical record Name now ends in `Sensor Configuration`. This changes the
persisted probe record key so cached port-as-Board records are not reused,
without changing sensor names or the actual NIC inventory path.

The Port.Configuration interface supplies `NetID`, `EID`, `PortNumber`, FRU `Manufacturer` /
`PartNumber` / `FRUValid`, `HasTemperatureSensor`, and
`TemperatureEntityInstance`. The Optical Probe requires a valid Broadcom FRU
whose PartNumber contains `BCM957608`. Every discovered port gets an Optical
ExternalSensor, including link-only ports with no temperature PDR.
`HasTemperatureSensor` still describes actual PDR presence, while
`TemperatureAvailable` describes the latest reading; neither gates the Probe.
Missing PDRs and unread/unavailable readings are published as NaN so the sensor
remains visible (shown as `--` in the Web UI), without retaining a stale reading.
Once readings recover, the same sensor is updated with the real temperature.
All discovered numeric sensors remain polled after an unavailable reading.
While any port lacks a temperature PDR or a finite reading, the service retries
FRU/PDR discovery after a 30-second cooldown (plus queued transport time).
An unchanged repository keeps existing readings and D-Bus interfaces; a failed
background discovery resumes polling the old model instead of resetting ASIC
telemetry. Changed PDRs rebuild the topology, allowing late-inserted modules to
gain a temperature sensor. Partial sensor failures no longer reset the whole
endpoint; three consecutive polls with every request failing still trigger
endpoint recovery. Unavailable/mismatched readings retain sensor IDs in LastError.
Optical mapping supports direct Ethernet Port temperature PDRs, physical
Port-to-media containment, and logical media/Port associations with physical
descendants. A logical member whose subtree holds several Ports (such as the
add-in card) identifies none of them; ambiguous associations remain unmapped
rather than guessed by ID.
Port counts and ambiguity checks include full (type, instance, container)
identities from numeric/state descriptors and all association parents/children,
not just runtime ports. Association-only ports prevent false unique mappings
but do not create additional sensors or inventory objects. Repeated references
to the same Entity count once; equal instances in different containers remain
distinct for these checks.
Media temperature PDRs are Celsius sensors on the network connector (299, as on
BCM957608-P2200GQF00) or the Connector itself (185, as on
BCM957608-P1400GDF00). All candidates are collected before choosing, so PDR
order never matters: a direct Port temperature wins over an associated media
PDR, and several candidates for one Port are rejected instead of letting the
last PDR win. Some firmware (BCM957608-P1400GDF00) publishes no Port-to-media
association at all; when the terminus has exactly one known Port and exactly
one media temperature PDR, they are paired because there is no choice to make.
This proves uniqueness, not PDR semantics. Two-Port NICs without associations
remain unmapped. The Port `TemperatureSource` property (`Direct`,
`Association`, `UniquePort` or `None`) and a journal line per Port record how
each mapping was chosen, or why a Port has none.
Pending poll results from an older discovery generation are discarded.
No extra ports are invented when the PDR topology contains no corresponding port.
Entity Manager hashes every property of its probed interface, so configuration
metadata is separated from the changing Port telemetry. The configuration
interface is created/removed alongside the Port interface on discovery/removal.
That hash is also the persisted record key, while record names come from
`$NetID`/`$EID`. Because the `FRU` interface carries `NetID` and `EID` (see the
D-Bus object layout above), a card that returns at another EID gets a new record
instead of reusing its persisted one with the old EID in the board and sensor
names. NIC records persisted by builds without these properties no longer match
and are rebuilt once from the templates, so thresholds customized on them return
to the JSON defaults. When an endpoint goes away, Entity Manager removes its
records; dbus-sensors patch
`1016-externalsensor-remove-sensors-when-configuration-is-removed.patch` makes
ExternalSensor drop the matching sensors instead of keeping them at NaN until it
restarts.

Sensor names are `NIC_<NetID>_<EID>_Port<PortNumber>_Optical_TEMP_C`.
The ASIC retains EntityInstance 1; port N uses N + 1, preserving existing
Port1/Port2 instances and supporting non-contiguous port numbers. The scoped
Entity Manager schema patch permits an exact `$Property` token for
ExternalSensor EntityInstance; runtime substitution preserves its numeric type.
The ASIC template defaults to warning 105 / critical 110 degrees C and the
Optical template to warning 95 / critical 100 degrees C. Thresholds come
only from these JSON defaults and from user settings: PDR thresholds are not
written to ExternalSensor, because its threshold setter persists every write
into the Entity Manager record (and missing PDR thresholds used to be written as
NaN). Thresholds already persisted as null/NaN by older builds are not repaired
automatically.
Each discovery logs its worker queue and run time (info when at least one
second or failed, otherwise debug), and an ASIC update gap above four seconds is
logged as a warning, to measure the shared worker against the five-second
ExternalSensor Timeout.

The Entity Manager recipe validates both JSON files and runs the template
contract tests. The C++ protocol tests cover zero, one, two, four, and sparse
Optical ports, a link-only port, sensor ID zero, NaN readings, and recovery. On-target
verification must additionally check Entity Manager configurations and actual
ExternalSensor objects against the discovered Port topology.

For a manual update of the complete feature, deploy the new daemon, BOTH JSON
files, and patched Entity Manager binary and schema, then
restart Entity Manager, ExternalSensor, and the PLDM NIC service; restart the MCTP
engine after the PLDM service to trigger endpoint registration. Entity Manager
can reuse persisted configurations when the firmware version is unchanged.
If the old fixed Port1/Port2 Exposes remain, back up the persisted configuration
and migrate only the affected Broadcom NIC records before restarting; do not
wipe unrelated inventory or customized thresholds. A changed firmware version
causes Entity Manager to regenerate configuration through its normal workflow.

For only the Optical inventory-hiding change, stop Entity Manager and
ExternalSensor, then deploy these files from the new Entity Manager package:

- `/usr/libexec/entity-manager/entity-manager`
- `/usr/share/entity-manager/configurations/mitac_ocpnic_pldm_mctp_optical_temperature.json`
- `/usr/share/entity-manager/configurations/schemas/global.json`

Start `xyz.openbmc_project.EntityManager.service` and
`xyz.openbmc_project.externalsensor.service`, then reload the Web UI. An old Entity
Manager binary ignores ConfigurationParent and still creates separate boards.
The PLDM daemon, MCTP core/driver, and Web UI do not need changes for this step.
On-target checks should show one NIC inventory object per NIC, Optical
Configuration.ExternalSensor children under that NIC, and unchanged temperature
sensor paths under `/xyz/openbmc_project/sensors/temperature`.
