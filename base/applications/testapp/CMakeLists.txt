
add_executable(testapp testapp.c testapp.rc)
set_module_type(testapp win32gui UNICODE)
add_importlibs(testapp comctl32 user32 gdi32 msvcrt kernel32)
add_cd_file(TARGET testapp DESTINATION reactos FOR all)
add_cd_file(TARGET testapp DESTINATION reactos/system32 FOR all)
