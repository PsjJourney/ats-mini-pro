# AsyncTCP 3.6.1 does not enable SO_REUSEADDR on listening sockets. After
# end()/begin(), accepted connections in TIME_WAIT can prevent binding port 80.
# Apply to a build-local copy so the component manager's checksums remain valid.
idf_component_get_property(async_tcp_dir esp32async__asynctcp COMPONENT_DIR)
idf_component_get_property(async_tcp_lib esp32async__asynctcp COMPONENT_LIB)
set(async_tcp_source "${async_tcp_dir}/src/AsyncTCP.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${async_tcp_source}")
file(READ "${async_tcp_source}" async_tcp_code)
set(bind_statement "    auto err = tcp_bind(pcb, &_addr, _port);")
string(FIND "${async_tcp_code}" "${bind_statement}" bind_position)
if(bind_position EQUAL -1)
    message(FATAL_ERROR "AsyncTCP listener changed; review the SO_REUSEADDR patch")
endif()
if(NOT CONFIG_LWIP_SO_REUSE)
    message(FATAL_ERROR "Web reconnect requires CONFIG_LWIP_SO_REUSE=y")
endif()
string(REPLACE "${bind_statement}"
    "    ip_set_option(pcb, SOF_REUSEADDR); // Allow listener restart with old connections.\n${bind_statement}"
    async_tcp_code "${async_tcp_code}")
set(async_tcp_patched "${CMAKE_BINARY_DIR}/patched/AsyncTCP.cpp")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/patched")
file(WRITE "${async_tcp_patched}" "${async_tcp_code}")
set_property(TARGET ${async_tcp_lib} PROPERTY SOURCES "${async_tcp_patched}")
