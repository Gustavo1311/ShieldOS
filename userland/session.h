// Shield OS - pedidos da interface grafica ao sistema.
#pragma once
#include <string>
#include <vector>

// Executa um pedido na thread da sessao. Retorna 0, o codigo de saida do comando
// ou um erro negativo (-errno). Em "out", registros usam campos terminados em '\0'.
int session_call(const std::vector<std::string> &args, std::string &out);
