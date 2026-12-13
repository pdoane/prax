# Mail: an account's mail stored offline in a database, the engine that syncs it with the IMAP server, the sender for
# outgoing messages, and message search.
pr_library(mail INCLUDE include
    src/mail_compose.cpp
    src/mail_connection.cpp
    src/mail_edit.cpp
    src/mail_engine.cpp
    src/mail_events.cpp
    src/mail_microsoft.cpp
    src/mail_identity.cpp
    src/mail_model.cpp
    src/mail_handoff.cpp
    src/mail_provider.cpp
    src/mail_record.cpp
    src/mail_search.cpp
    src/mail_send.cpp
    src/mail_sender_images.cpp
    src/mail_session.cpp
    src/mail_store.cpp
    src/mail_sync.cpp
)
target_link_libraries(pr_mail PUBLIC prax::core prax::date_time prax::dns prax::fetch prax::http prax::mime prax::net prax::oauth
                              prax::storage prax::tls
                              PRIVATE prax::core_cpp prax::digest prax::file prax::imap prax::sasl prax::smtp
                                      prax::unicode
                                      prax::url)

# The tests script their own server over the null network's stream pairs.
if (PR_DEVELOP AND PR_NET_NULL)
    pr_module_tests(mail
        tests/test_mail.cpp
        tests/test_mail_compose.cpp
        tests/test_mail_identity.cpp
        tests/test_mail_microsoft.cpp
        tests/test_mail_provider.cpp
        tests/test_mail_search.cpp
        tests/test_mail_send.cpp
        tests/test_mail_sender_images.cpp
        tests/test_mail_session.cpp
        tests/test_mail_store.cpp
    )
    target_link_libraries(mail_tests PRIVATE prax::dns prax::fetch prax::file prax::http prax::imap prax::net prax::sasl
        prax::storage harness_files simulated_disk)
    target_link_libraries(mail_tests PRIVATE prax::net_null)
    target_compile_definitions(mail_tests PRIVATE PR_MAIL_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/mail_tests_files")

    pr_module_stress(mail tests/stress_mail_faults.cpp)
    target_link_libraries(mail_stress PRIVATE prax::imap prax::net prax::net_null prax::storage simulated_disk)
endif()
