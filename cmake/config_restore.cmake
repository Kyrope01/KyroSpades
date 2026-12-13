# The other half of the stash: the player's config back in place once
# every post-build copy is done.
if(EXISTS "${RUNTIME_DIR}/config.ini.keep")
        if(EXISTS "${RUNTIME_DIR}/config.ini")
                file(REMOVE "${RUNTIME_DIR}/config.ini")
        endif()
        file(RENAME "${RUNTIME_DIR}/config.ini.keep" "${RUNTIME_DIR}/config.ini")
endif()
