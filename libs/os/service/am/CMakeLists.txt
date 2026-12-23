lichii_library(SOURCES application.cpp library.cpp DEPS base os/applet os/ipc os/kernel/memory os/service)
lichii_test(am SOURCES am.test.cpp DEPS os os/kernel/memory os/service/am)
