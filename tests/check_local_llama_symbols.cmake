execute_process(COMMAND "${nm}" -C --defined-only "${binary}"
    RESULT_VARIABLE status OUTPUT_VARIABLE symbols ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "Unable to read the llama.cpp probe symbols: ${error}")
endif()

foreach(symbol IN ITEMS ggml_log_set ggml_backend_reg_count llama_backend_init whisper_init_from_file_with_params)
    string(REGEX MATCHALL " [Tt] ${symbol}\n" definitions "${symbols}")
    list(LENGTH definitions count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "Expected one definition of ${symbol}, found ${count}")
    endif()
endforeach()

if(symbols MATCHES " [Tt] (llama_server|server_http_context::start)[(]")
    message(FATAL_ERROR "The probe linked the llama.cpp router or listener")
endif()
