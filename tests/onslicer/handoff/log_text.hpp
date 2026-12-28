#ifndef onslicer_tests_log_text_hpp_
#define onslicer_tests_log_text_hpp_

#include <boost/log/core.hpp>
#include <boost/log/expressions.hpp>
#include <boost/log/sinks/sync_frontend.hpp>
#include <boost/log/sinks/text_ostream_backend.hpp>
#include <boost/make_shared.hpp>
#include <boost/shared_ptr.hpp>

#include <sstream>
#include <string>

// What was logged while it lives.
class LogText
{
public:
    LogText() : m_text(boost::make_shared<std::ostringstream>()), m_sink(boost::make_shared<Sink>())
    {
        m_sink->locked_backend()->add_stream(m_text);
        boost::log::core::get()->add_sink(m_sink);
    }
    ~LogText() { boost::log::core::get()->remove_sink(m_sink); }
    std::string text() const { m_sink->flush(); return m_text->str(); }
    bool        has(const std::string &part) const { return text().find(part) != std::string::npos; }

private:
    using Sink = boost::log::sinks::synchronous_sink<boost::log::sinks::text_ostream_backend>;
    boost::shared_ptr<std::ostringstream> m_text;
    boost::shared_ptr<Sink>               m_sink;
};

#endif // onslicer_tests_log_text_hpp_
