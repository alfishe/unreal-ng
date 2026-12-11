#include "plancontrol.h"

#include <fstream>
#include <sstream>

#include "debugger/plan/plan.h"
#include "emulator/emulator.h"
#include "emulator/execution/runcontrol.h"
#include "emulator/state/statenodejson.h"

namespace plan
{

namespace
{

ControlOutcome Refuse(int status, const char* code, const std::string& message)
{
    ControlOutcome outcome;
    outcome.status = status;
    outcome.code = code;
    outcome.body["ok"] = false;
    outcome.body["error"] = message;
    outcome.text = "plan not run: " + message;
    return outcome;
}

bool LoadPlan(const std::string& planOrPath, std::string& json, std::string& error)
{
    const size_t first = planOrPath.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && planOrPath[first] == '{')
    {
        json = planOrPath;
        return true;
    }
    std::ifstream in(planOrPath, std::ios::binary);
    if (!in)
    {
        error = "no plan file '" + planOrPath + "'";
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0 || static_cast<size_t>(size) > kMaxPlanBytes)
    {
        error = "plan: at most " + std::to_string(kMaxPlanBytes) + " bytes";
        return false;
    }
    in.seekg(0);
    std::ostringstream text;
    text << in.rdbuf();
    json = text.str();
    return true;
}

}  // namespace

ControlOutcome Control(Emulator* emulator, const std::string& planText, bool validateOnly, const std::string& outPath,
                       const execution::Requester* requester)
{
    if (!emulator)
        return Refuse(404, "not_found", "no such emulator");
    if (requester && execution::RunControl::HeldByOther(emulator->GetContext(), *requester))
        return Refuse(409, "run_control_held", "Run-control held by another surface");
    if (emulator->IsRunning() && !emulator->IsPaused())
        return Refuse(409, "conflict", "the machine is running: pause it first (a plan drives the machine itself)");
    std::string json, error;
    if (!LoadPlan(planText, json, error))
        return Refuse(400, "invalid_argument", error);
    Plan plan;
    if (!ParseText(json, plan, error) || !Validate(plan, *emulator, error))
        return Refuse(400, "invalid_argument", error);

    ControlOutcome outcome;
    if (validateOnly)
    {
        outcome.body["ok"] = true;
        outcome.body["valid"] = true;
        outcome.body["steps"] = static_cast<uint64_t>(plan.steps.size());
        outcome.body["expanded_steps"] = static_cast<uint64_t>(plan.expandedSteps);
        outcome.text = "plan valid: " + std::to_string(plan.steps.size()) + " steps, " +
                       std::to_string(plan.expandedSteps) + " when expanded";
        return outcome;
    }
    const Report report = Execute(plan, *emulator);
    outcome.body = ReportNode(report);
    outcome.text = ReportText(report);
    if (!outPath.empty())
    {
        std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
        if (out)
            out << StateNodeToJsonText(outcome.body);
        if (!out)
        {
            outcome.body["out_error"] = "could not write '" + outPath + "'";
            outcome.text += "\n(could not write '" + outPath + "')";
        }
        else
            outcome.body["out"] = outPath;
    }
    return outcome;
}

}  // namespace plan
