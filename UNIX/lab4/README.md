```sh
docker compose up -d --build --scale worker=1
docker compose ps
```

```sh
curl -s http://localhost:8084/primes -H 'Content-Type: application/json' -d '{"numbers":[4000000,4500000,5000000,4000000,4500000,5000000,4000000,4500000,5000000]}'
```

```sh
docker compose up -d --scale worker=3
docker compose ps
docker compose logs worker
```

```sh
curl -s http://localhost:8084/primes -H 'Content-Type: application/json' -d '{"numbers":[4000000,4500000,5000000,4000000,4500000,5000000,4000000,4500000,5000000]}'
```

```sh
docker compose down
```
