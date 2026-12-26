# Makes every global definition in a static library weak:
#     cmake -DARCHIVE=... -DAR=... -DNM=... -DOBJCOPY=... -DWORK_DIR=...
#         -P WeakenArchive.cmake
#
# A program can then bring its own version of a function, and can name the
# library twice, as -lpthread followed by -pthread (which VitaSDK's GCC turns
# into --whole-archive) does.  VitaSDK's library allows most of the latter
# because a plain -lpthread takes only a few of its members.
#
# Each object is treated on its own, by the names it defines.  Weakening the
# whole archive would also make the references between members weak, and those
# are what brings the rest of the library in (see pte_anchors).  An attribute
# in the source would stop the compiler from inlining within a file.

foreach(variable IN ITEMS ARCHIVE AR NM OBJCOPY WORK_DIR)
    if(NOT ${variable})
        message(FATAL_ERROR "WeakenArchive.cmake needs ${variable}")
    endif()
endforeach()

function(run output)
    execute_process(
        COMMAND ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE code
        OUTPUT_VARIABLE text
        ERROR_VARIABLE errors
    )
    if(NOT code EQUAL 0)
        message(FATAL_ERROR "${ARGN}: ${code}\n${errors}")
    endif()
    set(${output} "${text}" PARENT_SCOPE)
endfunction()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

run(members "${AR}" t "${ARCHIVE}")
string(REGEX MATCHALL "[^\r\n]+" members "${members}")
set(unique ${members})
list(REMOVE_DUPLICATES unique)
if(NOT members OR NOT "${unique}" STREQUAL "${members}")
    message(FATAL_ERROR "${ARCHIVE} is empty or repeats a member name")
endif()
run(ignored "${AR}" x "${ARCHIVE}")

foreach(member IN LISTS members)
    run(symbols "${NM}" -g --defined-only "${member}")
    string(REGEX MATCHALL "[0-9a-fA-F]+ [TDBRC] [^\r\n]+" symbols "${symbols}")
    list(TRANSFORM symbols REPLACE "^[^ ]+ . " "")
    if(symbols)
        list(JOIN symbols "\n" symbols)
        file(WRITE "${WORK_DIR}/symbols" "${symbols}\n")
        run(ignored "${OBJCOPY}" --weaken-symbols=symbols "${member}")
    endif()
endforeach()

run(ignored "${AR}" rcs weakened.a ${members})
file(RENAME "${WORK_DIR}/weakened.a" "${ARCHIVE}")
file(REMOVE_RECURSE "${WORK_DIR}")
