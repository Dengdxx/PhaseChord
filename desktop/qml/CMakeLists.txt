add_library(phasechord_qml_plugins INTERFACE)
set_target_properties(phasechord_qml_plugins PROPERTIES
    QT_QML_IMPORT_PATH "${CMAKE_BINARY_DIR}")
qt6_import_qml_plugins(phasechord_qml_plugins)
