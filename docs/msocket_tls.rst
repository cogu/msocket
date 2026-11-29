TLS Configuration (msocket_tls)
===============================

The ``msocket_tls`` module provides TLS and mutual TLS (mTLS) configuration objects used by :cpp:func:`msocket_connect_tls` and :cpp:func:`msocket_server_start_tls` when ``msocket`` is built with ``MSOCKET_ENABLE_TLS``.

Security & Timeout Behavior
---------------------------

* **Fail-closed configuration**: If any configured CA certificate, server/client certificate, or private key file cannot be parsed — or if ``require_client_cert`` is enabled without a CA certificate — TLS setup fails and returns an error rather than falling back to unverified mode.
* **Bounded TLS handshakes**: Handshakes are bounded by ``handshake_timeout_ms`` (defaulting to ``MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS`` = 5000 ms) so stalled peers cannot hold worker threads indefinitely. On timeout or handshake rejection, ``stream_disconnected`` is invoked cleanly.

Constants & Data Types
----------------------

.. doxygendefine:: MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS

.. doxygenstruct:: msocket_tls_config_tag
   :members:

API Reference
-------------

Lifecycle Functions
~~~~~~~~~~~~~~~~~~~

.. doxygenfunction:: msocket_tls_config_create
.. doxygenfunction:: msocket_tls_config_destroy
.. doxygenfunction:: msocket_tls_config_new
.. doxygenfunction:: msocket_tls_config_delete

Certificate and Verification Options
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. doxygenfunction:: msocket_tls_config_set_ca_cert
.. doxygenfunction:: msocket_tls_config_set_server_cert
.. doxygenfunction:: msocket_tls_config_set_client_cert
.. doxygenfunction:: msocket_tls_config_set_require_client_cert
.. doxygenfunction:: msocket_tls_config_set_handshake_timeout_ms
