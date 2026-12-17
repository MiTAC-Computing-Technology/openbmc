project(
  'pldm-mctp-nic',
  'cpp',
  version: '1.0',
  license: 'Apache-2.0',
  default_options: ['cpp_std=c++23', 'warning_level=3', 'werror=true'],
  meson_version: '>=1.1.1',
)

add_project_arguments('-DBOOST_ASIO_HAS_THREADS', language: 'cpp')

boost = dependency('boost', include_type: 'system')
threads = dependency('threads')
sdbusplus = dependency('sdbusplus', include_type: 'system')
phosphor_logging = dependency('phosphor-logging')
libpldm = dependency('libpldm')
systemd = dependency('systemd')

protocol = static_library(
  'pldm-nic-protocol',
  [
    'mctp_transport.cpp',
    'pldm_client.cpp',
    'pldm_fru.cpp',
    'pldm_pdr.cpp',
    'pldm_model.cpp',
  ],
  dependencies: [threads, libpldm],
)

executable(
  'pldm-mctp-nic',
  [
    'main.cpp',
    'dbus_server.cpp',
    'external_sensor_bridge.cpp',
  ],
  link_with: protocol,
  dependencies: [boost, threads, sdbusplus, phosphor_logging, libpldm],
  install: true,
)

shared_module(
  'mctp-pldm-nic-driver',
  'mctp-pldm-nic-driver.cpp',
  name_prefix: 'lib',
  dependencies: [sdbusplus, phosphor_logging],
  install: true,
  install_dir: get_option('libdir') / 'mitac-mctp-pcie-vdm-drivers',
)

if get_option('tests').allowed()
  protocol_test = executable(
    'test-pldm-mctp-nic',
    'test_pldm.cpp',
    link_with: protocol,
    dependencies: [threads, libpldm],
  )
  test('pldm-mctp-nic-protocol', protocol_test)
endif

systemd_system_unit_dir = systemd.get_variable(
  'systemdsystemunitdir',
  pkgconfig_define: ['prefix', get_option('prefix')],
)
install_data(
  'xyz.openbmc_project.PLDMMctpNIC.service',
  install_dir: systemd_system_unit_dir,
)
