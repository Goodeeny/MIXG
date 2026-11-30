// MIX.G — компилятор плана (control-поток).
//
// Читает EngineModel и собирает иммутабельный Plan: топо-порядок, раскладка
// рабочих буферов, узлы цепочек. Перенос состояния (adopt) между ревизиями
// плана — отдельный шаг, выполняется в Session перед публикацией.
#pragma once

#include "plan/Model.h"
#include "plan/Plan.h"

#include <memory>
#include <string>

namespace mixg {

class PlanCompiler {
public:
    // Скомпилировать план из модели. prev — предыдущая опубликованная ревизия
    // (nullptr допустим); используется для переноса состояния узлов.
    // Возвращает nullptr при ошибке; текст — в error.
    std::unique_ptr<Plan> compile(const EngineModel& model,
                                  const Plan* prev,
                                  std::string* error) const;
};

} // namespace mixg
