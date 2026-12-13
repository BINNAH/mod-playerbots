#ifndef PLAYERBOTS_MOVEMENT_OBSERVATION_H
#define PLAYERBOTS_MOVEMENT_OBSERVATION_H

class MovementAction;

struct MovementDispatch
{
    char const* reason = nullptr;
    float x = 0;
    float y = 0;
    float z = 0;
};

// Optional scoped observation of one synchronous movement action. Nested
// actions and other map threads cannot overwrite the caller's result.
class MovementObservation
{
public:
    explicit MovementObservation(MovementAction const* action) : _action(action), _previous(_current)
    {
        _current = this;
    }

    ~MovementObservation() { _current = _previous; }
    MovementObservation(MovementObservation const&) = delete;
    MovementObservation& operator=(MovementObservation const&) = delete;

    static void Record(MovementAction const* action, char const* reason, float x, float y, float z)
    {
        if (_current && _current->_action == action)
            _current->dispatch = {reason, x, y, z};
    }

    MovementDispatch dispatch;

private:
    MovementAction const* _action;
    MovementObservation* _previous;
    inline static thread_local MovementObservation* _current = nullptr;
};

#endif
