project(urpc)

add_library(
    ${PROJECT_NAME}
    src/urpc.c
    src/urpc_server.c
    src/urpc_mbox.c
    src/urpc_mbox_server.c
)

target_include_directories(${PROJECT_NAME} PUBLIC include)
target_link_libraries(${PROJECT_NAME} PUBLIC xos driver)
