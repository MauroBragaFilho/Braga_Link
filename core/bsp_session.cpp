#include "bsp_session.hpp"

#include <algorithm>

namespace bdsm::bsp {

const char *state_name(SessionState s)
{
	switch (s) {
	case SessionState::Idle:
		return "idle";
	case SessionState::Discovering:
		return "discovering";
	case SessionState::Connecting:
		return "connecting";
	case SessionState::Authenticating:
		return "authenticating";
	case SessionState::Ready:
		return "ready";
	case SessionState::Receiving:
		return "receiving";
	case SessionState::NoSignal:
		return "no_signal";
	case SessionState::Reconnecting:
		return "reconnecting";
	}
	return "idle";
}

const char *error_name(SessionError e)
{
	switch (e) {
	case SessionError::None:
		return "none";
	case SessionError::NoCredentials:
		return "no_credentials";
	case SessionError::Auth:
		return "auth";
	case SessionError::Busy:
		return "busy";
	case SessionError::Version:
		return "version";
	case SessionError::Codec:
		return "codec";
	case SessionError::Format:
		return "format";
	case SessionError::Internal:
		return "internal";
	case SessionError::Rate:
		return "rate";
	case SessionError::Timeout:
		return "timeout";
	case SessionError::Network:
		return "network";
	case SessionError::Protocol:
		return "protocol";
	case SessionError::HeartbeatLost:
		return "heartbeat_lost";
	case SessionError::SourceClosed:
		return "source_closed";
	case SessionError::NoMedia:
		return "no_media";
	}
	return "none";
}

SessionError error_from_code(const std::string &code)
{
	if (code == "AUTH")
		return SessionError::Auth;
	if (code == "BUSY")
		return SessionError::Busy;
	if (code == "VERSION")
		return SessionError::Version;
	if (code == "CODEC")
		return SessionError::Codec;
	if (code == "FORMAT")
		return SessionError::Format;
	if (code == "RATE")
		return SessionError::Rate;
	if (code == "INTERNAL")
		return SessionError::Internal;
	return SessionError::Protocol;
}

using T = SessionAction::Type;

SessionActions SessionMachine::begin_connect(bool endpoint_known, int64_t now_ms)
{
	// Conexao nova = sessao nova: a pausa (STOP) era da sessao anterior. Se a fonte continuar
	// pausada, ela manda STOP de novo depois do READY.
	paused_ = false;
	if (endpoint_known) {
		enter(SessionState::Connecting, now_ms);
		return {{T::ConnectTcp, 0}};
	}
	enter(SessionState::Discovering, now_ms);
	return {{T::ResolveEndpoint, 0}};
}

SessionActions SessionMachine::start(bool endpoint_known, int64_t now_ms)
{
	if (state_ != SessionState::Idle)
		return {};
	error_ = SessionError::None;
	paused_ = false;
	last_media_ms_ = -1;
	backoff_.reset();
	return begin_connect(endpoint_known, now_ms);
}

SessionActions SessionMachine::stop()
{
	if (state_ == SessionState::Idle)
		return {};
	state_ = SessionState::Idle;
	paused_ = false;
	return {{T::StopMedia, 0}, {T::CloseTcp, 0}};
}

SessionActions SessionMachine::reconnect_now(bool endpoint_known, int64_t now_ms)
{
	if (state_ == SessionState::Idle)
		return start(endpoint_known, now_ms);
	backoff_.reset();
	error_ = SessionError::None;
	paused_ = false;
	last_media_ms_ = -1;
	SessionActions a = {{T::StopMedia, 0}, {T::CloseTcp, 0}};
	SessionActions b = begin_connect(endpoint_known, now_ms);
	a.insert(a.end(), b.begin(), b.end());
	return a;
}

SessionActions SessionMachine::on_endpoint_resolved(int64_t now_ms)
{
	if (state_ != SessionState::Discovering)
		return {};
	enter(SessionState::Connecting, now_ms);
	return {{T::ConnectTcp, 0}};
}

SessionActions SessionMachine::on_tcp_connected(int64_t now_ms)
{
	if (state_ != SessionState::Connecting)
		return {};
	enter(SessionState::Authenticating, now_ms);
	return {{T::SendHello, 0}};
}

SessionActions SessionMachine::on_welcome(int64_t now_ms)
{
	if (state_ != SessionState::Authenticating)
		return {};
	enter(SessionState::Ready, now_ms);
	last_media_ms_ = -1;
	return {{T::SendReady, 0}, {T::StartMedia, 0}};
}

SessionActions SessionMachine::fail(SessionError e, int64_t now_ms)
{
	if (state_ == SessionState::Idle)
		return {};
	error_ = e;
	paused_ = false; // a sessao caiu: a pausa nao vale para a proxima (nem trava a reconexao por silencio)
	// credencial recusada/ausente nao se resolve sozinha: tenta devagar (15 s)
	int64_t delay = (int64_t)(backoff_.next() * 1000.0);
	if (e == SessionError::Auth || e == SessionError::NoCredentials || e == SessionError::Version ||
	    e == SessionError::Codec)
		delay = 15000;
	last_delay_ms_ = delay;
	enter(SessionState::Reconnecting, now_ms);
	return {{T::StopMedia, 0}, {T::CloseTcp, 0}, {T::ScheduleReconnect, delay}};
}

SessionActions SessionMachine::on_tcp_closed(int64_t now_ms)
{
	if (state_ == SessionState::Idle || state_ == SessionState::Reconnecting)
		return {};
	return fail(SessionError::Network, now_ms);
}

SessionActions SessionMachine::on_media(int64_t now_ms)
{
	last_media_ms_ = now_ms;
	if (state_ == SessionState::Ready || state_ == SessionState::NoSignal) {
		bool first = state_ == SessionState::Ready;
		enter(SessionState::Receiving, now_ms);
		error_ = SessionError::None;
		if (first)
			backoff_.reset(); // a sessao funcionou: o proximo recuo volta a 1 s
	}
	return {};
}

SessionActions SessionMachine::on_reconnect_due(bool endpoint_known, int64_t now_ms)
{
	if (state_ != SessionState::Reconnecting)
		return {};
	paused_ = false; // redundante com o begin_connect, mas explicito: a reconexao nunca herda a pausa
	return begin_connect(endpoint_known, now_ms);
}

SessionActions SessionMachine::tick(int64_t now_ms)
{
	switch (state_) {
	case SessionState::Connecting:
		if (now_ms - since_ms_ > to_.connect_ms)
			return fail(SessionError::Timeout, now_ms);
		break;
	case SessionState::Authenticating:
		if (now_ms - since_ms_ > to_.auth_ms)
			return fail(SessionError::Timeout, now_ms);
		break;
	case SessionState::Ready:
		if (now_ms - since_ms_ > to_.first_media_ms) {
			enter(SessionState::NoSignal, now_ms);
			silence_since_ms_ = since_ms_ - to_.first_media_ms;
		}
		break;
	case SessionState::Receiving:
		if (last_media_ms_ >= 0 && now_ms - last_media_ms_ > to_.no_signal_ms) {
			enter(SessionState::NoSignal, now_ms);
			silence_since_ms_ = last_media_ms_;
		}
		break;
	case SessionState::NoSignal:
		if (!paused_ && now_ms - silence_since_ms_ > to_.reconnect_after_silence_ms)
			return fail(SessionError::NoMedia, now_ms);
		break;
	default:
		break;
	}
	return {};
}

// ------------------------------------------------------------------------------ HeartbeatTracker
void HeartbeatTracker::start(int64_t now_ms)
{
	started_ = true;
	next_send_ms_ = now_ms; // o primeiro sai logo
	last_ack_ms_ = now_ms;
	next_id_ = 1;
	pending_.clear();
	have_rtt_ = false;
	rtt_ms_ = srtt_ms_ = 0;
}

bool HeartbeatTracker::due(int64_t now_ms, int64_t &id, int64_t &ts_ms)
{
	if (!started_ || now_ms < next_send_ms_)
		return false;
	id = next_id_++;
	ts_ms = now_ms;
	pending_[id] = now_ms;
	while (pending_.size() > 16)
		pending_.erase(pending_.begin());
	next_send_ms_ = now_ms + interval_;
	return true;
}

bool HeartbeatTracker::on_ack(int64_t id, int64_t now_ms)
{
	auto it = pending_.find(id);
	if (it == pending_.end())
		return false;
	double rtt = (double)(now_ms - it->second);
	pending_.erase(it);
	last_ack_ms_ = now_ms;
	rtt_ms_ = rtt;
	srtt_ms_ = have_rtt_ ? srtt_ms_ + (rtt - srtt_ms_) / 8.0 : rtt;
	have_rtt_ = true;
	return true;
}

} // namespace bdsm::bsp
