cmake_minimum_required(VERSION 3.20)
find_package(PebbleSDK REQUIRED HINTS $ENV{PEBBLE_SDK})
project(my_simple_analog C)
pebble_app(SOURCES src/simple_analog.c)
