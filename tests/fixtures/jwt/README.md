# JWT fixtures

`main-go-fsd.jwt` was signed by main's `fsd.MakeJwtToken` (golang-jwt/jwt v5.2.2) with secret
`test-secret-0123456789abcdef0123456789`, claims `token_type=fsd`, `cid=1000`, `first_name=Ada`,
`last_name=Lovelace`, `network_rating=5`, valid until 2101. `tests/unit/test_app.c` verifies it, proving
tokens issued by the Go server keep working after migration.
