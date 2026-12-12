// The plan's report (plan.h): the node every plane sends and the summary lines

#include "plan.h"

#include <cstdio>
#include <sstream>

#include "emulator/state/statenodejson.h"

namespace plan
{

StateNode ReportNode(const Report& report)
{
    StateNode node = StateNode::Object();
    node["ok"] = report.ok;
    if (!report.error.empty())
    {
        node["error"] = report.error;
        return node;
    }
    node["completed_steps"] = static_cast<uint64_t>(report.completedSteps);
    node["tstates"] = report.tstates;
    node["frames"] = report.frames;
    StateNode observations = StateNode::Array();
    for (const Observation& o : report.observations)
    {
        StateNode item = o.data.isObject() ? o.data : StateNode::Object();
        StateNode head = StateNode::Object();
        head["step"] = static_cast<uint64_t>(o.step);
        head["op"] = o.op;
        if (!o.name.empty())
            head["name"] = o.name;
        for (auto& member : item.members)
            head.members.push_back(std::move(member));
        observations.items.push_back(std::move(head));
    }
    node["observations"] = std::move(observations);
    if (report.truncated)
        node["observations_truncated"] = true;
    StateNode artifacts = StateNode::Array();
    for (const Artifact& a : report.artifacts)
    {
        StateNode item = StateNode::Object();
        item["kind"] = a.kind;
        item["path"] = a.path;
        item["step"] = static_cast<uint64_t>(a.step);
        artifacts.items.push_back(std::move(item));
    }
    node["artifacts"] = std::move(artifacts);
    if (report.invariants.kind != StateNode::Kind::Null)
        node["invariants"] = report.invariants;
    if (report.failure.failed)
    {
        const Report::Failure& f = report.failure;
        node["failed_step"] = static_cast<uint64_t>(f.step);
        StateNode failure = StateNode::Object();
        failure["op"] = f.op;
        if (!f.name.empty())
            failure["name"] = f.name;
        StateNode path = StateNode::Array();
        for (const size_t i : f.repeatPath)
            path.items.push_back(StateNode(static_cast<uint64_t>(i)));
        failure["repeat_path"] = std::move(path);
        failure["message"] = f.message;
        if (!f.comparison.empty())
            failure["comparison"] = f.comparison;
        if (f.actual.kind != StateNode::Kind::Null)
            failure["actual"] = f.actual;
        if (f.expected.kind != StateNode::Kind::Null)
            failure["expected"] = f.expected;
        if (!f.detail.members.empty())
            failure["detail"] = f.detail;
        failure["state"] = f.state;
        node["failure"] = std::move(failure);
    }
    return node;
}

std::string ReportText(const Report& report, size_t maxLines)
{
    std::ostringstream out;
    if (!report.error.empty())
    {
        out << "plan not run: " << report.error;
        return out.str();
    }
    if (report.ok)
        out << "plan ok: " << report.completedSteps << " steps, " << report.tstates << " T, " << report.frames
            << " frames";
    else
    {
        const Report::Failure& f = report.failure;
        out << "plan failed at step " << f.step << " (" << f.op;
        if (!f.name.empty())
            out << " '" << f.name << "'";
        if (!f.repeatPath.empty())
        {
            out << ", repeat";
            for (const size_t i : f.repeatPath)
                out << " " << i;
        }
        out << "): " << f.message;
        // A fraction (an SSIM, a ratio) reads in 4 significant digits; the report's JSON keeps the full value
        auto shown = [](const StateNode& value) {
            if (value.kind != StateNode::Kind::Double)
                return StateNodeToJsonText(value);
            char text[32];
            std::snprintf(text, sizeof(text), "%.4g", value.d);
            return std::string(text);
        };
        if (f.actual.kind != StateNode::Kind::Null && f.actual.kind != StateNode::Kind::String)
            out << " (actual " << shown(f.actual) << ", expected " << shown(f.expected) << ")";
        else if (f.actual.kind == StateNode::Kind::String && f.detail.find("at"))
            out << " (actual " << f.actual.s << ", expected " << f.expected.s << ")";
        if (const StateNode* pc = f.state.find("pc"))
            out << "; pc " << pc->s;
        out << "\n" << report.completedSteps << " steps done, " << report.tstates << " T, " << report.frames << " frames";
    }
    size_t lines = 0;
    for (const Observation& o : report.observations)
    {
        if (lines == maxLines)
        {
            out << "\n... " << (report.observations.size() - lines) << " more observations";
            break;
        }
        out << "\n  " << o.step << " " << o.op;
        if (!o.name.empty())
            out << " '" << o.name << "'";
        out << ": " << StateNodeToJsonText(o.data);
        ++lines;
    }
    for (const Artifact& a : report.artifacts)
        out << "\n  " << a.kind << " " << a.path;
    if (const StateNode* v = report.invariants.find("violations"))
        if (const StateNode* total = v->find("total"))
            out << "\n  invariants: " << total->i << " violation(s)";
    return out.str();
}

}  // namespace plan
