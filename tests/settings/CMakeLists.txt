configure_file(inventory.tsv inventory.tsv COPYONLY)
lichii_test(store SOURCES store.test.cpp DEPS settings)
