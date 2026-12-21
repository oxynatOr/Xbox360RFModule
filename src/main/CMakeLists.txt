idf_component_register(SRCS "rfmodule.c" "button.c" "main.c" "settings.c" "logbuf.c" "maint.c"
                    INCLUDE_DIRS ".")

# The web page is embedded gzip-compressed (about a quarter of the size) and served with
# "Content-Encoding: gzip".
idf_build_get_property(python PYTHON)
set(page_src "${CMAKE_CURRENT_SOURCE_DIR}/../web/index.html")
set(page_gz "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
add_custom_command(OUTPUT "${page_gz}"
    COMMAND ${python} -c "import gzip,sys; open(sys.argv[2],'wb').write(gzip.compress(open(sys.argv[1],'rb').read(), 9, mtime=0))" "${page_src}" "${page_gz}"
    DEPENDS "${page_src}"
    VERBATIM)
add_custom_target(web_page_gz DEPENDS "${page_gz}")
add_dependencies(${COMPONENT_LIB} web_page_gz)
target_add_binary_data(${COMPONENT_LIB} "${page_gz}" BINARY)
