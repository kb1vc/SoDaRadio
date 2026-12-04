find_package(Qt6 REQUIRED COMPONENTS Core)

add_executable(SoDaCreateConfig SoDaCreateConfig.cxx ConfigFormat_${SODA_PLATFORM}.cxx)

target_link_libraries(SoDaCreateConfig
  SoDaUtils::sodautils
  Qt6::Core
)

install(TARGETS SoDaCreateConfig DESTINATION bin)
