# HTTP and WebSocket share SimpleWeb types and include guards. Publish one
# flat tree: only the WS fork provides the frame helpers and error_code overload.
function(optionx_stage_simpleweb output_dir)
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    foreach(header IN ITEMS client_http client_https server_http server_https)
        configure_file("${root}/Simple-Web-Server/${header}.hpp" "${output_dir}/${header}.hpp" COPYONLY)
    endforeach()
    foreach(header IN ITEMS client_ws client_wss server_ws server_wss
                            asio_compatibility crypto mutex status_code utility)
        configure_file("${root}/Simple-WebSocket-Server/${header}.hpp" "${output_dir}/${header}.hpp" COPYONLY)
    endforeach()
endfunction()
