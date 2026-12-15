project(driver)

FILE(GLOB SRCS src/**/*.c)
add_library(${PROJECT_NAME} ${SRCS})
target_include_directories(${PROJECT_NAME} PUBLIC include)
target_include_directories(${PROJECT_NAME} PUBLIC src/private_include)
target_link_libraries(${PROJECT_NAME} PUBLIC bsp dbg xos)
