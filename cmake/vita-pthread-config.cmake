# find_package(vita-pthread) makes "pthread" in target_link_libraries() mean this
# library.  Without it the name still means VitaSDK's own.
include("${CMAKE_CURRENT_LIST_DIR}/vita-pthread-targets.cmake")
