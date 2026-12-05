obj-m += rw-driver.o
rw-driver-y := rw_driver.o memko_touch.o

# 出包前必须让 .ko 里不带构建机痕迹，两条一起用：
#   -g0                     不生成 DWARF。.debug_* 里有源码绝对路径、类型与行号，
#                           等于把构建机与源码结构一起交出去。
#   -ffile-prefix-map=$(src)=/build
#                           把 __FILE__ 写进 .rodata 的路径重写成 /build。
#                           只用 -g0 不够：anon_ring.h / api_proxy.h 的路径来自
#                           字符串常量而不是调试段，strip 之后再扫仍然在。
# .symtab 必须保留 —— 内核模块加载时要用它解析重定位，strip --strip-debug
# 只删 .debug_*、不动 .symtab（厂商 .ko 也是这个形态）。
ccflags-y += -g0
ccflags-y += -ffile-prefix-map=$(src)=/build
