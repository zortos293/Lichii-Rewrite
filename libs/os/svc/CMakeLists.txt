lichii_osgen(svc OUTPUTS svc FILES os/svc/hos.svc SOURCES os/svc/hos.svc.cpp)
lichii_library(
  SOURCES svc.cpp guest.cpp calls.cpp memory.cpp ${svc}
  DEPS base cpu os/kernel os/kernel/memory os/kernel/sched os/kernel/sync os/ipc os/service
)
lichii_test(calls SOURCES calls.test.cpp DEPS os/svc)
