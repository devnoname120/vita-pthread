function(pte_enable_warnings target)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
            -Wpedantic
            -Wshadow
            $<$<COMPILE_LANGUAGE:C>:-Wstrict-prototypes>
        )
    elseif(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    endif()
endfunction()
