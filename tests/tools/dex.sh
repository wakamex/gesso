#!/bin/sh
# Runs Dex, an OpenID Connect server, on this machine for gs_oauth's tests: its sign-in page signs a
# made-up user in by itself. Needs podman. Stop it with "podman stop gesso-dex".
#   tests/tools/dex.sh && GS_TEST_OAUTH_ISSUER=http://127.0.0.1:5556/dex zig build test
set -eu
podman run --rm -d --name gesso-dex -p 127.0.0.1:5556:5556 --entrypoint sh docker.io/dexidp/dex:v2.43.1 -c 'cat > /tmp/dex.yaml <<YAML
issuer: http://127.0.0.1:5556/dex
storage: { type: memory }
web: { http: 0.0.0.0:5556 }
oauth2: { skipApprovalScreen: true }
connectors: [{ type: mockCallback, id: mock, name: Mock }]
staticClients: [{ id: gesso-test, name: gesso, public: true, redirectURIs: ["gesso-test://callback"] }]
YAML
exec dex serve /tmp/dex.yaml'
until curl -sf http://127.0.0.1:5556/dex/healthz >/dev/null; do sleep 0.2; podman container exists gesso-dex; done
