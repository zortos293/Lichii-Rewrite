lichii_osgen(svc OUTPUTS svc FILES os/svc/hos.svc SOURCES os/svc/hos.svc.cpp)
lichii_library(SOURCES svc.cpp ${svc} DEPS base os/kernel)
