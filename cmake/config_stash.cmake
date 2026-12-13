# The post-build copies rewrite everything under build/KyroSpades, and the
# runtime config.ini lives there: stashed aside here, it survives the
# copies, whatever they carry. RUNTIME_DIR comes from the caller's -D.
if(EXISTS "${RUNTIME_DIR}/config.ini" AND EXISTS "${RUNTIME_DIR}/config.ini.keep")
        file(REMOVE "${RUNTIME_DIR}/config.ini.keep")
endif()
if(EXISTS "${RUNTIME_DIR}/config.ini.keep")
        # A build died before restoring: the kept copy is the player's own.
        file(RENAME "${RUNTIME_DIR}/config.ini.keep" "${RUNTIME_DIR}/config.ini")
endif()
if(EXISTS "${RUNTIME_DIR}/config.ini")
        file(RENAME "${RUNTIME_DIR}/config.ini" "${RUNTIME_DIR}/config.ini.keep")
endif()
