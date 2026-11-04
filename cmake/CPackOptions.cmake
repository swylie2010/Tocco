# CPackOptions.cmake -- per-package settings CPack reads while it builds each package
# (CPACK_PROJECT_CONFIG_FILE). R32: the file a person downloads is called Tocco-Setup.exe,
# the one name the README links to (.../releases/latest/download/Tocco-Setup.exe). The
# portable ZIP keeps a versioned name so the two can never be mistaken for each other.
if(CPACK_GENERATOR STREQUAL "NSIS")
    set(CPACK_PACKAGE_FILE_NAME "Tocco-Setup")
else()
    set(CPACK_PACKAGE_FILE_NAME "Tocco-${CPACK_PACKAGE_VERSION}-win64-portable")
endif()
