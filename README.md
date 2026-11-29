# Live Collab

Mod do Geometry Dash (Geode) para editar a mesma fase com até 5 amigos em tempo real, e jogar ao mesmo tempo.

- Tudo que alguém cria, move, apaga, edita ou desfaz aparece para todos na hora
- Cursores dos outros jogadores com nome
- Playtest simultâneo: quem está jogando aparece para os outros como "fantasma"
- Um jogador hospeda (o servidor fica dentro do mod); os outros entram por IP via Radmin VPN ou Tailscale

**Requer:** Geometry Dash 2.2091 (Steam, PC) com Geode 6.1.0. Todos com a mesma versão do mod.

## Instalar
1. Baixe o `LiveCollab-vX.Y.Z.zip` em [Releases](../../releases)
2. Feche o GD, extraia o zip e clique duas vezes em `Instalar.bat`
3. Veja o `LEIA-ME.txt` do zip para hospedar/entrar

> Não está no index do Geode: o index não aceita mods escritos majoritariamente com IA, e este foi.

## Compilar
```powershell
./build.ps1          # Release: instala no GD e gera o zip da release
./build.ps1 -Test    # inclui o modo de teste com bots (não distribua esse)
```
Requer: Visual Studio com C++, Geode CLI e `GEODE_SDK` apontando para o SDK v6.1.0.

## Testar
```powershell
./test/run-tests.ps1   # sem o jogo: protocolo, rede e 200 partidas simuladas de 5 jogadores
./test/run-ingame.ps1  # com o jogo (após build -Test): 2 GDs + bots, compara as fases no fim
```

## Arquitetura
| Arquivo | Papel |
|---|---|
| `src/protocol.hpp` | formato das mensagens e validação (dado de rede não é confiável) |
| `src/net.*` | TCP/Winsock numa thread própria, TCP_NODELAY, acorda na hora a cada envio |
| `src/sync.hpp` | ordem global do host, edições otimistas, hash + resync automático |
| `src/session.*` | liga o editor do GD ao motor: detecta edições comparando estado (sem hook por ferramenta) |
| `src/ui.cpp` | botões "Collab", popups e GD sem pausar em segundo plano durante uma sala |
| `src/test/test_mode.cpp` | bots do teste no jogo (só com `-Test`) |
| `dist/` | instalador e leia-me que vão no zip da release |
